#include <stdio.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "apps.h"
#include "settings.h"
#include "svc_time.h"
#include "ui.h"
#include "svc_ancs.h"
#include "svc_notif.h"
#include "svc_alarm.h"
#include "watch_drivers.h"
#include "watch_face.h"

static const char *TAG = "ui";

#define C_BG   0x000000
#define C_TILE 0x141414
#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF

typedef enum { V_FACE, V_LAUNCHER, V_APP } view_t;


static lv_obj_t *s_face, *s_launcher, *s_app;
static void (*s_app_create)(lv_obj_t *parent);
static view_t s_view = V_FACE;
static lv_obj_t *s_face_dot;    /* unread-alert dot, above every face */
static bool s_dot_shown;
static lv_obj_t *s_alarm_page;
static void dot_refresh(void);
/* set when an app was opened straight off a face: back then means the face */
static bool s_app_from_face;

static volatile uint32_t s_renders;

static void render_ready_cb(lv_event_t *e)
{
    (void)e;
    s_renders++;
}

/* Test hook: print every visible object on the active screen with its geometry and
 * text, so layout rules (no overlaps, nothing in the corner radius) can be asserted
 * from a script instead of by eye. */
static lv_obj_tree_walk_res_t dump_walk_cb(lv_obj_t *o, void *ud)
{
    (void)ud;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const char *txt = "";
    if (lv_obj_check_type(o, &lv_label_class)) {
        txt = lv_label_get_text(o);
    } else if (lv_obj_check_type(o, &lv_textarea_class)) {
        txt = lv_textarea_get_text(o);
    }
    lv_obj_t *par = lv_obj_get_parent(o);
    int z = par ? (int)lv_obj_get_index(o) : -1;
    int n = par ? (int)lv_obj_get_child_count(par) : 0;
    printf("OBJ %d %d %d %d %d %d %d \"%s\"\n", (int)a.x1, (int)a.y1, (int)a.x2,
           (int)a.y2, lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? 1 : 0, z, n, txt);
    return LV_OBJ_TREE_WALK_NEXT;
}

static lv_obj_t *s_best_scroll;
static int s_best_range;

static void scan_scrollable(lv_obj_t *o)
{
    if (!o) {
        return;
    }
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) {
        int range = (int)(lv_obj_get_scroll_top(o) + lv_obj_get_scroll_bottom(o));
        /* the app shell is scrollable too but never overflows; the real list has
         * the big range, so prefer the greatest range instead of the first hit */
        if (range > s_best_range) {
            s_best_range = range;
            s_best_scroll = o;
        }
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        scan_scrollable(lv_obj_get_child(o, (int32_t)i));
    }
}

static lv_obj_t *find_scrollable(lv_obj_t *root)
{
    s_best_scroll = NULL;
    s_best_range = 0;
    scan_scrollable(root);
    return s_best_scroll;
}

static void scroll_all(lv_obj_t *o, int y)
{
    if (!o) {
        return;
    }
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) &&
        lv_obj_get_scroll_top(o) + lv_obj_get_scroll_bottom(o) > 0) {
        lv_obj_scroll_to_y(o, y, LV_ANIM_OFF);
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        scroll_all(lv_obj_get_child(o, (int32_t)i), y);
    }
}

/* Scroll the active page; used by the scroll-position regression test. Hits every
 * scrollable so it does not matter which container owns the content. */
void ui_scroll_to(int y)
{
    lv_obj_t *root = s_app ? s_app : lv_screen_active();
    /* scroll ranges are only known after a layout pass */
    lv_obj_update_layout(root);
    scroll_all(root, y);
}

/* ---- transient banner ---------------------------------------------------- */
/* Called from the BLE host task, so it hops to the LVGL task instead of touching
 * objects directly. */
#define C_TOAST 0x1A1D24
static char s_toast_msg[64];
static uint32_t s_toast_ms = 2500;
static lv_obj_t *s_toast;

static void toast_show_cb(void *arg)
{
    (void)arg;
    if (s_toast) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }
    if (!s_toast_msg[0] || !lv_display_get_default()) {
        return;
    }
    s_toast = lv_label_create(lv_layer_top());
    lv_obj_remove_style_all(s_toast);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(C_TOAST), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_toast, 22, 0);
    lv_obj_set_style_pad_hor(s_toast, 20, 0);
    lv_obj_set_style_pad_ver(s_toast, 14, 0);
    lv_obj_set_style_text_color(s_toast, lv_color_hex(0xF2F5FF), 0);
    lv_obj_set_style_text_font(s_toast, &lv_font_montserrat_20, 0);
    lv_label_set_text(s_toast, s_toast_msg);
    lv_obj_set_style_max_width(s_toast, 300, 0);
    /* vertically centred: the glass corners are round, so anything at the very
     * top or bottom edge loses its corners */
    lv_obj_align(s_toast, LV_ALIGN_CENTER, 0, 0);
    s_toast_msg[0] = '\0';
    lv_obj_delete_delayed(s_toast, s_toast_ms);
    s_toast = NULL;
}

static void toast_set(const char *msg, uint32_t ms)
{
    if (!msg || !msg[0]) {
        return;
    }
    snprintf(s_toast_msg, sizeof(s_toast_msg), "%s", msg);
    s_toast_ms = ms ? ms : 2500;
    lv_async_call(toast_show_cb, NULL);
}

void ui_toast(const char *msg)
{
    toast_set(msg, 2500);
}

/* A message that must outlive the default: sleep mode tells the wearer how to get
 * the screen back, and 2.5 s of a 5 s darkening is a race the user can lose. */
void ui_toast_for(const char *msg, uint32_t ms)
{
    toast_set(msg, ms);
}

/* ---- corner audit -------------------------------------------------------- */
/* The glass is a rounded rectangle: R64 on a 410 px wide panel. Anything drawn
 * inside a corner's 64 px square is partly or wholly hidden, which is how the
 * calculator's digits and bottom buttons disappeared. This walks the live tree
 * and reports text/clickable objects that intrude, so layouts are judged against
 * the real screen instead of by eye. */
/* Measured from the failures: a chip at x=18,y=26 was cut, the calculator's display
 * row at x=22,y=44 was cut and its bottom keys at x=390,y=468 were cut. R=104 is the
 * smallest radius that accounts for all three; 76 was too optimistic and the audit
 * passed screens that were visibly clipped. */
#define CORNER_R 104

static int isqrt_i(int v)
{
    int d = 0;
    while (d * d < v) {
        d++;
    }
    return d;
}

static int audit_walk(lv_obj_t *root, char *out, size_t cap, size_t *used, int W, int H);

static int audit_one(lv_obj_t *o, char *out, size_t cap, size_t *used, int W, int H)
{
    const bool clickable = lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE);
    const char *txt = lv_obj_check_type(o, &lv_label_class) ? lv_label_get_text(o) : NULL;
    const bool has_text = txt && txt[0] && txt[0] != ' ';
    const int w = lv_obj_get_width(o), h = lv_obj_get_height(o);
    /* a full-bleed list or page background is clipped on purpose; what must never
     * be clipped is a label or an actual button */
    const bool real_button = clickable && w <= 220 && h <= 130 && w > 8 && h > 8;
    if (!has_text && !real_button) {
        return 0;
    }
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE)) {
        return 0;   /* a scrolling list is clipped by design; its rows are checked */
    }
    /* ...and so is anything inside one: a row half-scrolled off the bottom edge
     * reported a 49 px corner hit on settings that no wearer can ever see. Walk the
     * ancestors, not just the object. */
    for (lv_obj_t *p = lv_obj_get_parent(o); p; p = lv_obj_get_parent(p)) {
        if (lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE)) {
            return 0;
        }
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);   /* absolute: get_x/y is relative to the parent */
    if (a.x1 >= a.x2 || a.y1 >= a.y2) {
        return 0;
    }
    if (a.y2 < 0 || a.y1 > H || a.x2 < 0 || a.x1 > W) {
        return 0;   /* scrolled out of view */
    }
    int worst = 0, wx = 0, wy = 0;
    struct { int cx, cy, px, py; } c4[2][2] = {
        { { CORNER_R, CORNER_R, a.x1, a.y1 },
          { W - CORNER_R, CORNER_R, a.x2, a.y1 } },
        { { CORNER_R, H - CORNER_R, a.x1, a.y2 },
          { W - CORNER_R, H - CORNER_R, a.x2, a.y2 } },
    };
    for (int iy = 0; iy < 2; iy++) {
        for (int ix = 0; ix < 2; ix++) {
            int cx = c4[iy][ix].cx, cy = c4[iy][ix].cy;
            int px = c4[iy][ix].px, py = c4[iy][ix].py;
            int inx = (ix == 0) ? (px < cx) : (px > cx);
            int iny = (iy == 0) ? (py < cy) : (py > cy);
            if (!inx || !iny) {
                continue;
            }
            int dx = px - cx, dy = py - cy;
            int d2 = dx * dx + dy * dy;
            if (d2 > CORNER_R * CORNER_R) {
                int d = isqrt_i(d2);
                if (d - CORNER_R > worst) {
                    worst = d - CORNER_R;
                    wx = cx;
                    wy = cy;
                }
            }
        }
    }
    if (worst <= 0) {
        return 0;
    }
    if (*used < cap) {
        *used += snprintf(out + *used, cap - *used, "%s %s %d,%d-%d,%d clip %dpx @%d,%d\n",
                          has_text ? "text" : "btn", has_text ? txt : "hit",
                          (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, worst, wx, wy);
    }
    return 1;
}

static int audit_walk(lv_obj_t *root, char *out, size_t cap, size_t *used, int W, int H)
{
    int bad = 0;
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *o = lv_obj_get_child(root, i);
        if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        bad += audit_one(o, out, cap, used, W, H);
        if (lv_obj_get_child_count(o)) {
            bad += audit_walk(o, out, cap, used, W, H);
        }
    }
    return bad;
}

int ui_audit_corners(char *out, size_t cap)
{
    lv_obj_t *roots[3] = {s_app, s_launcher, s_face};
    size_t used = 0;
    int bad = 0;
    int W = lv_display_get_horizontal_resolution(NULL);
    int H = lv_display_get_vertical_resolution(NULL);
    if (used < cap) {
        used += snprintf(out + used, cap - used, "R=%d screen %dx%d\n", CORNER_R, W, H);
    }
    for (int r = 0; r < 3; r++) {
        lv_obj_t *root = roots[r];
        if (!root || !lv_obj_is_valid(root) || lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        bad += audit_walk(root, out, cap, &used, W, H);
    }
    if (used < cap) {
        snprintf(out + used, cap - used, "%d intrusive\n", bad);
    }
    return bad;
}

/* ---- measurement pattern ------------------------------------------------- */
/* A full-bleed white sheet: photograph it and fit the glass outline to get the
 * real corner radius instead of guessing at it. */
static lv_obj_t *s_white;

void ui_sheet(uint32_t rgb, bool on)
{
    if (on) {
        if (!s_white) {
            s_white = lv_obj_create(lv_layer_top());
            lv_obj_remove_style_all(s_white);
            lv_obj_set_size(s_white, LV_PCT(100), LV_PCT(100));
            lv_obj_set_pos(s_white, 0, 0);
            lv_obj_set_style_bg_opa(s_white, LV_OPA_COVER, 0);
            lv_obj_remove_flag(s_white, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_set_style_bg_color(s_white, lv_color_hex(rgb), 0);
    } else if (s_white) {
        lv_obj_delete(s_white);
        s_white = NULL;
    }
}

void ui_white(bool on)
{
    ui_sheet(0xFFFFFF, on);
}

void ui_dump(void)
{
    /* geometry is only valid after a layout pass, and a page opened in the same
     * console command has not been laid out yet */
    lv_obj_update_layout(lv_screen_active());
    printf("VIEW %s\n", ui_view_name());
    if (s_app && !lv_obj_has_flag(s_app, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_tree_walk(s_app, dump_walk_cb, NULL);
    } else {
        lv_obj_tree_walk(lv_screen_active(), dump_walk_cb, NULL);
    }
    lv_obj_t *top = lv_layer_top();
    if (lv_obj_get_child_count(top) > 0) {      /* dialogs live here, not in s_app */
        printf("LAYER_TOP\n");
        lv_obj_update_layout(top);
        lv_obj_tree_walk(top, dump_walk_cb, NULL);
    }
    lv_obj_t *sc = find_scrollable(s_app ? s_app : lv_screen_active());
    printf("SCROLL %d\n", sc ? (int)lv_obj_get_scroll_y(sc) : -1);
    printf("END\n");
}

uint32_t ui_render_count(void) { return s_renders; }

bool ui_app_showing(void (*create)(lv_obj_t *parent))
{
    return s_view == V_APP && s_app_create == create && s_app && lv_obj_is_valid(s_app);
}

const char *ui_view_name(void)
{
    switch (s_view) {
    case V_FACE: return "face";
    case V_LAUNCHER: return "launcher";
    default: return "app";
    }
}
static int s_idx;
static int s_batt = -1;
static bool s_chg;

static const watch_face_t *const k_faces[WATCH_FACE_COUNT] = {
    &face_digital, &face_minimal, &face_info,
};

/* ---------- swipe ---------- */

static lv_point_t s_press;

static void press_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_active();
    if (indev) {
        lv_indev_get_point(indev, &s_press);
        ESP_LOGI(TAG, "press  %d,%d view=%s", (int)s_press.x, (int)s_press.y,
                 ui_view_name());
    } else {
        ESP_LOGW(TAG, "press  without indev");
    }
}

static void face_release_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int dx = (int)p.x - (int)s_press.x;
    int dy = (int)p.y - (int)s_press.y;

    ESP_LOGI(TAG, "release %d,%d d=(%d,%d)", (int)p.x, (int)p.y, dx, dy);

    if (abs(dx) > 60 && abs(dx) > abs(dy)) {
        int n = (s_idx + (dx < 0 ? 1 : -1) + WATCH_FACE_COUNT) % WATCH_FACE_COUNT;
        ESP_LOGI(TAG, "swipe %s -> face %d", dx < 0 ? "left" : "right", n);
        ui_set_face(n, true);
    } else if (dy < -80 && abs(dy) > abs(dx)) {
        ESP_LOGI(TAG, "swipe up -> launcher");
        ui_back();   /* up = launcher (from a face: open it) */
    } else if (dy > 80 && abs(dy) > abs(dx)) {
        ESP_LOGI(TAG, "swipe down -> alerts");
        /* opened from the face, so going back belongs at the face, not the launcher */
        s_app_from_face = true;
        ui_open_app(app_notif_create);
    }
}

static void click_cb(lv_event_t *e)
{
    (void)e;
    ESP_LOGI(TAG, "click");
}

static void launcher_release_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int dy = (int)p.y - (int)s_press.y;
    ESP_LOGI(TAG, "release %d,%d dy=%d", (int)p.x, (int)p.y, dy);
    if (dy > 90) {
        ESP_LOGI(TAG, "swipe down -> face");
        ui_set_face(s_idx, false);
    }
}

/* ---------- views ---------- */

static void hide_all(void)
{
    if (s_face) lv_obj_add_flag(s_face, LV_OBJ_FLAG_HIDDEN);
    if (s_launcher) lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
    if (s_app) lv_obj_add_flag(s_app, LV_OBJ_FLAG_HIDDEN);
}

static void show_face(int idx)
{
    if (idx < 0 || idx >= WATCH_FACE_COUNT) {
        idx = 0;
    }
    s_idx = idx;
    g_settings.face = (uint8_t)idx;

    hide_all();
    if (s_face) {
        lv_obj_delete_async(s_face);   /* we may be inside its own event */
    }
    s_face = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_face);
    lv_obj_set_size(s_face, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_face, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_face, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_face, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_face, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_face, face_release_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_face, click_cb, LV_EVENT_CLICKED, NULL);

    k_faces[idx]->create(s_face);

    /* unread dot lives on the face container, so it survives face switches */
    s_face_dot = lv_obj_create(s_face);
    lv_obj_remove_style_all(s_face_dot);
    lv_obj_set_size(s_face_dot, 14, 14);
    lv_obj_set_style_radius(s_face_dot, 7, 0);
    lv_obj_set_style_bg_color(s_face_dot, lv_color_hex(C_ACC), 0);
    lv_obj_set_style_bg_opa(s_face_dot, LV_OPA_COVER, 0);
    lv_obj_align(s_face_dot, LV_ALIGN_TOP_MID, 0, 40);   /* top centre: the digital face's
                                                        seconds sit top-left, the battery
                                                        top-right */
    lv_obj_add_flag(s_face_dot, LV_OBJ_FLAG_EVENT_BUBBLE);  /* taps must still reach the face */
    /* Born hidden: dot_refresh() only toggles on change, so a visible-by-default dot
     * would never be hidden when the first refresh finds unread == 0 */
    lv_obj_add_flag(s_face_dot, LV_OBJ_FLAG_HIDDEN);
    s_dot_shown = false;
    dot_refresh();
    s_view = V_FACE;
    ui_tick();
}

static void calc_tile_cb(lv_obj_t *parent)
{
    (void)app_calc_create(parent);
}

static void tile_cb(lv_event_t *e)
{
    void (*fn)(lv_obj_t *) = (void (*)(lv_obj_t *))lv_event_get_user_data(e);
    s_app_from_face = false;
    ui_open_app(fn);
}

/* 118x118 with a 14 px label was a fingertip miss on this glass; two wide tiles
 * per row keep the label legible and the whole tile comfortably tappable */
static lv_obj_t *add_tile(lv_obj_t *parent, int x, int y, int w, int h, const char *sym,
                          const char *label, void (*fn)(lv_obj_t *), uint32_t accent)
{
    lv_obj_t *t = lv_obj_create(parent);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, w, h);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_style_radius(t, 26, 0);
    lv_obj_set_style_bg_color(t, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t, tile_cb, LV_EVENT_CLICKED, (void *)fn);

    lv_obj_t *i = lv_label_create(t);
    lv_obj_set_style_text_font(i, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(i, lv_color_hex(accent), 0);
    lv_label_set_text(i, sym);
    lv_obj_align(i, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *l = lv_label_create(t);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_FG), 0);
    lv_label_set_text(l, label);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 24);
    return t;
}

static void show_launcher(void)
{
    hide_all();
    if (!s_launcher) {
        s_launcher = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(s_launcher);
        lv_obj_set_size(s_launcher, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(s_launcher, lv_color_hex(C_BG), 0);
        lv_obj_set_style_bg_opa(s_launcher, LV_OPA_COVER, 0);
        lv_obj_add_flag(s_launcher, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_launcher, press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(s_launcher, launcher_release_cb, LV_EVENT_RELEASED, NULL);

        lv_obj_t *h = lv_label_create(s_launcher);
        lv_obj_set_style_text_font(h, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(h, lv_color_hex(C_DIM), 0);
        lv_label_set_text(h, "APPS");
        lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 24);

        /* nine apps in a 3x3 grid: two columns could not hold them without a
         * fifth row, and a fifth row runs into the corner radius */
        /* Alerts left the grid: a swipe down from any face already opens it, and the
         * slot is better spent on something the watch does not otherwise show. */
        add_tile(s_launcher,  18,  62, 122, 122, LV_SYMBOL_EYE_CLOSE, "Sleep",   app_sleep_create,    0x9BB4FF);
        add_tile(s_launcher, 144,  62, 122, 122, LV_SYMBOL_SETTINGS, "Settings", app_settings_create, C_ACC);
        add_tile(s_launcher, 270,  62, 122, 122, LV_SYMBOL_PLAY,     "Steps",    app_steps_create,    0x6BE585);
        add_tile(s_launcher,  18, 192, 122, 122, LV_SYMBOL_EDIT,     "Notes",    app_recorder_create, 0xB18CFF);
        add_tile(s_launcher, 144, 192, 122, 122, "+",                "Calc",     calc_tile_cb,        C_ACC);
        add_tile(s_launcher, 270, 192, 122, 122, LV_SYMBOL_LOOP,     "Stopwatch",app_stopwatch_create, 0x6BE585);
        add_tile(s_launcher,  18, 322, 122, 122, LV_SYMBOL_REFRESH,  "Timer",    app_timer_create,    0xFFB020);
        add_tile(s_launcher, 144, 322, 122, 122, LV_SYMBOL_BATTERY_FULL, "Power", app_power_create,   0x6BE585);
        add_tile(s_launcher, 270, 322, 122, 122, LV_SYMBOL_LIST,     "About",    app_about_create,    0xB18CFF);
    }
    lv_obj_remove_flag(s_launcher, LV_OBJ_FLAG_HIDDEN);
    s_view = V_LAUNCHER;
    ESP_LOGI(TAG, "launcher shown: children=%u hidden=%d",
             (unsigned)lv_obj_get_child_count(s_launcher),
             (int)lv_obj_has_flag(s_launcher, LV_OBJ_FLAG_HIDDEN));
}

void ui_open_app(void (*create)(lv_obj_t *parent))
{
    hide_all();
    if (s_app) {
        /* lv_obj_clean() only removes children, so the page's own LV_EVENT_DELETE
         * never fired: every app's lv_timer outlived its screen and kept writing
         * into deleted labels, which is what wedged the UI when a second app was
         * opened. Delete the page itself (async - we are usually inside its own
         * event) and build a fresh one. */
        lv_obj_delete_async(s_app);
        s_app = NULL;
    }
    {
        s_app = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(s_app);
        lv_obj_set_size(s_app, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(s_app, lv_color_hex(C_BG), 0);
        lv_obj_set_style_bg_opa(s_app, LV_OPA_COVER, 0);
        lv_obj_add_flag(s_app, LV_OBJ_FLAG_CLICKABLE);
        /* only the page's own list scrolls; a scrollable shell makes every scroll
         * target ambiguous and swallowed the settings list's position */
        lv_obj_remove_flag(s_app, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(s_app, press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(s_app, launcher_release_cb, LV_EVENT_RELEASED, NULL);
    }
    lv_obj_remove_flag(s_app, LV_OBJ_FLAG_HIDDEN);
    s_view = V_APP;
    s_app_create = create;
    create(s_app);
}

void ui_refresh_app(void)
{
    if (s_view != V_APP || !s_app || !s_app_create) {
        return;
    }
    if (s_app_create == app_notif_create) {
        app_notif_rebuild();
    } else if (s_app_create == app_recorder_create) {
        app_recorder_rebuild();
    }
}

void ui_back(void)
{
    if (s_view == V_FACE) {
        show_launcher();          /* swipe up from a face */
    } else if (s_view == V_APP) {
        if (s_app_from_face) {
            show_face(s_idx);
        } else {
            show_launcher();
        }
    } else if (s_view == V_LAUNCHER) {
        show_face(s_idx);
    }
}

/* Whatever the watch is showing, come back to the clock. */
void ui_go_home(void)
{
    s_app_from_face = false;
    if (s_view != V_FACE) {
        show_face(s_idx);
    }
}

static void alarm_tap_cb(lv_event_t *e)
{
    (void)e;
    svc_alarm_stop();
}

void ui_alarm_show(void)
{
    if (s_alarm_page) {
        return;
    }
    lv_obj_t *p = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(p, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p, alarm_tap_cb, LV_EVENT_CLICKED, NULL);
    s_alarm_page = p;

    lv_obj_t *t = lv_label_create(p);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "ALARM");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 70);

    struct tm now;
    char buf[16] = "--:--";
    if (svc_time_now(&now)) {
        snprintf(buf, sizeof(buf), "%02d:%02d", now.tm_hour, now.tm_min);
    }
    lv_obj_t *big = lv_label_create(p);
    lv_obj_set_style_text_font(big, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(big, lv_color_hex(C_FG), 0);
    lv_label_set_text(big, buf);
    lv_obj_align(big, LV_ALIGN_CENTER, 0, -30);

    lv_obj_t *h = lv_label_create(p);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(h, lv_color_hex(C_DIM), 0);
    lv_label_set_text(h, "tap to stop");
    lv_obj_align(h, LV_ALIGN_CENTER, 0, 80);
    ESP_LOGI("ui", "alarm overlay shown");
}

void ui_alarm_hide(void)
{
    if (s_alarm_page) {
        lv_obj_delete(s_alarm_page);
        s_alarm_page = NULL;
        ESP_LOGI("ui", "alarm overlay hidden");
    }
}

void ui_set_face(int idx, bool persist)
{
    if (persist) {
        settings_save();
    }
    show_face(idx);
}

void ui_set_brightness(uint8_t pct)
{
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    g_settings.brightness = pct;
    bsp_display_brightness_set(pct);
}

/* Shows or hides the unread dot. Cheap: it only touches LVGL when the state flips. */
static void dot_refresh(void)
{
    if (!s_face_dot || !lv_obj_is_valid(s_face_dot)) {
        return;
    }
    bool show = wd_notif_unread() > 0;
    if (show == s_dot_shown) {
        return;
    }
    s_dot_shown = show;
    if (show) {
        lv_obj_remove_flag(s_face_dot, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_face_dot, LV_OBJ_FLAG_HIDDEN);
    }
}

/* Called from the notification paths (arrival, read, clear) so the face dot is
 * correct the moment the panel wakes, rather than only on the next face tick. */
void ui_notif_dot_refresh(void)
{
    dot_refresh();
}

/* Console probe: proves the dot agrees with the unread count without relying on
 * a screenshot, since live notifications keep moving the count. */
#define TOUCH_MIN 44

static int s_tgt_n;
static char *s_tgt_buf;
static size_t s_tgt_len, s_tgt_used;

static lv_obj_tree_walk_res_t target_walk_cb(lv_obj_t *o, void *ud)
{
    (void)ud;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    bool interactive = lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE);
    if (!interactive) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    if ((w >= TOUCH_MIN && h >= TOUCH_MIN) || w < 3 || h < 3) {
        return LV_OBJ_TREE_WALK_NEXT;   /* big enough, or an empty layout container */
    }
    const char *txt = lv_obj_check_type(o, &lv_label_class) ? lv_label_get_text(o) : "";
    if (s_tgt_used < s_tgt_len) {
        s_tgt_used += (size_t)snprintf(s_tgt_buf + s_tgt_used, s_tgt_len - s_tgt_used,
                                       "SMALL %dx%d at %d,%d \"%s\"\n", w, h,
                                       (int)a.x1, (int)a.y1, txt);
    }
    s_tgt_n++;
    return LV_OBJ_TREE_WALK_NEXT;
}

int ui_audit_targets(char *buf, size_t len)
{
    s_tgt_n = 0;
    s_tgt_buf = buf;
    s_tgt_len = len;
    s_tgt_used = 0;
    buf[0] = 0;
    lv_obj_t *root = (s_app && !lv_obj_has_flag(s_app, LV_OBJ_FLAG_HIDDEN)) ? s_app : lv_screen_active();
    lv_obj_update_layout(root);
    lv_obj_tree_walk(root, target_walk_cb, NULL);
    return s_tgt_n;
}

void ui_notif_dot_debug(void)
{
    bool exists = s_face_dot && lv_obj_is_valid(s_face_dot);
    bool hidden = exists && lv_obj_has_flag(s_face_dot, LV_OBJ_FLAG_HIDDEN);
    printf("dot: unread=%d exists=%d hidden=%d\n", wd_notif_unread(), exists ? 1 : 0,
           hidden ? 1 : 0);
}

void ui_tick(void)
{
    if (s_view != V_FACE || !s_face) {
        return;
    }
    dot_refresh();
    struct tm now;
    if (!svc_time_now(&now)) {
        return;
    }
    int batt = wd_pmu_battery_pct();
    bool chg = wd_pmu_charging();
    s_batt = batt;
    s_chg = chg;
    k_faces[s_idx]->update(&now, batt, chg);
}

void ui_start(void)
{
    lv_display_add_event_cb(lv_display_get_default(), render_ready_cb,
                            LV_EVENT_RENDER_READY, NULL);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);
    show_face(g_settings.face);
    ESP_LOGI(TAG, "UI up, face=%s", k_faces[s_idx]->name);
}

/* ---------- pairing prompt ------------------------------------------------- */

/* A Just Works bond is unauthenticated: nothing proves the phone on the other end
 * is the one in your hand. Pebble pairs with LE Secure Connections, MITM required
 * and display-yes/no, which is why a phone will treat it as a real accessory. The
 * six digits are shown here and confirmed on the glass. */

static lv_obj_t *s_pair_page;
static uint32_t s_pair_code;
static bool s_pair_need_confirm;

static void pair_btn_cb(lv_event_t *e)
{
    bool accept = (bool)(intptr_t)lv_event_get_user_data(e);
    if (s_pair_page) {
        lv_obj_t *p = s_pair_page;
        s_pair_page = NULL;
        lv_obj_delete_async(p);
    }
    show_face(s_idx);
    wd_ancs_passkey_answer(accept);
}

static lv_obj_t *pair_button(lv_obj_t *parent, const char *text, int x, uint32_t bg,
                             bool accept)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 160, 84);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_style_radius(b, 24, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, pair_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)accept);

    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(accept ? C_BG : C_FG), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static void pair_show_cb(void *arg)
{
    (void)arg;
    hide_all();
    if (s_pair_page) {
        lv_obj_delete_async(s_pair_page);
        s_pair_page = NULL;
    }
    s_pair_page = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_pair_page);
    lv_obj_set_size(s_pair_page, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_pair_page, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_pair_page, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_pair_page, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_pair_page);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_DIM), 0);
    lv_label_set_text(title, s_pair_need_confirm ? "Do these codes match?" : "Enter on phone");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 96);

    char code[8];
    snprintf(code, sizeof(code), "%06lu", (unsigned long)s_pair_code);
    lv_obj_t *num = lv_label_create(s_pair_page);
    lv_obj_set_style_text_font(num, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(num, lv_color_hex(C_FG), 0);
    lv_label_set_text(num, code);
    lv_obj_align(num, LV_ALIGN_TOP_MID, 0, 172);

    if (s_pair_need_confirm) {
        lv_obj_t *row = lv_obj_create(s_pair_page);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 380, 84);
        lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 300);
        pair_button(row, "Cancel", 0, C_TILE, false);
        pair_button(row, "Match", 220, C_ACC, true);
    } else {
        lv_obj_t *hint = lv_label_create(s_pair_page);
        lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(C_DIM), 0);
        lv_label_set_text(hint, "Type this code on your phone");
        lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 268);
    }
}

static void pair_dismiss_cb(void *arg)
{
    (void)arg;
    if (s_pair_page) {
        lv_obj_t *p = s_pair_page;
        s_pair_page = NULL;
        lv_obj_delete_async(p);
        show_face(s_idx);
    }
}

void ui_pair_prompt(uint16_t conn, uint32_t passcode, bool need_confirm)
{
    (void)conn;
    s_pair_code = passcode;
    s_pair_need_confirm = need_confirm;
    lv_async_call(pair_show_cb, NULL);
}

void ui_pair_dismiss(void)
{
    lv_async_call(pair_dismiss_cb, NULL);
}
