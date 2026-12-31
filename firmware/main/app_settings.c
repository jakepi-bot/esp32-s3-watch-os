/* Settings: a scrollable list plus two sub-pages (network list, password entry).
 *
 * Pages live inside this one app view so "back" walks the pages instead of dumping
 * you on the launcher.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "apps.h"
#include "settings.h"
#include "svc_steps.h"
#include "svc_ancs.h"
#include "svc_conn.h"
#include "ui.h"
#include "watch_drivers.h"
#include "watch_face.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414

static const char *TAG = "settings";

typedef enum { PG_MAIN, PG_WIFI, PG_PASS, PG_HERMES, PG_LINK } page_t;

static page_t s_page;
static lv_obj_t *s_parent;
static lv_obj_t *s_root;   /* page id lives in s_page; this is the object */
static lv_obj_t *s_scroll;
static lv_timer_t *s_poll;
static char s_pending_ssid[33];

void app_settings_rebuild(void);

/* ---------------- chrome ---------------- */

static void back_cb(lv_event_t *e)
{
    (void)e;
    if (s_page == PG_LINK) {
        s_page = PG_WIFI;
        app_settings_rebuild();
        return;
    }
    if (s_page != PG_MAIN) {
        s_page = PG_MAIN;
        app_settings_rebuild();
        return;
    }
    ui_back();
}

static lv_obj_t *s_header;

static void header_invalidate_cb(lv_event_t *e)
{
    (void)e;
    if (s_header) {
        lv_obj_invalidate(s_header);
    }
}

static void header(lv_obj_t *parent, const char *title)
{
    /* An opaque bar that owns the back button and the title and is kept on top.
     * Clearing LV_OBJ_FLAG_OVERFLOW_VISIBLE on the list was not enough - this LVGL
     * build still drew scrolled rows above the list's own top edge, over the title -
     * so the header paints last and hides whatever scrolls up behind it. */
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 410, 104);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t *back = lv_obj_create(bar);
    lv_obj_remove_style_all(back);
    /* the panel's corner radius eats anything this close to the edge */
    lv_obj_set_size(back, 72, 72);
    lv_obj_set_pos(back, 22, 46);
    lv_obj_set_style_radius(back, 36, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *chev = lv_label_create(back);
    lv_obj_set_style_text_font(chev, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(chev, lv_color_hex(C_FG), 0);
    lv_label_set_text(chev, LV_SYMBOL_LEFT);
    lv_obj_center(chev);

    lv_obj_t *t = lv_label_create(bar);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 62);

    s_header = bar;
}

static lv_obj_t *scroll_area(lv_obj_t *parent, int top)
{
    lv_obj_t *sc = lv_obj_create(parent);
    lv_obj_remove_style_all(sc);
    lv_obj_set_size(sc, 410, 502 - top);
    lv_obj_set_pos(sc, 0, top);
    lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(sc, LV_DIR_VER);
    /* the shell is not scrollable any more, so this list has to own it - and until
     * it did, the whole page including the header scrolled */
    lv_obj_add_flag(sc, LV_OBJ_FLAG_SCROLLABLE);
    /* clip_corner is what actually clips children to this box in LVGL 9;
     * clearing OVERFLOW_VISIBLE alone did nothing here */
    lv_obj_set_style_clip_corner(sc, true, 0);
    lv_obj_set_scrollbar_mode(sc, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_add_flag(sc, LV_OBJ_FLAG_EVENT_BUBBLE);
    return sc;
}

/* ---------------- rows ---------------- */

static lv_obj_t *row_label(lv_obj_t *parent, const char *text, int y, bool dim)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(dim ? C_DIM : C_FG), 0);
    lv_label_set_text(l, text);
    lv_obj_set_pos(l, 28, y + 20);
    return l;
}

static void wifi_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    g_settings.wifi_on = on;
    settings_save();
    if (on) {
        wd_conn_wifi_note_use();   /* a hand on the switch is the request */
    }
    esp_err_t err = wd_conn_wifi_set_enabled(on);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi switch failed: %s", esp_err_to_name(err));
    }
    if (on && g_settings.wifi_ssid[0]) {
        char pw[WD_PASS_MAX] = {0};
        settings_get_wifi_password(pw, sizeof(pw));
        wd_conn_wifi_join(g_settings.wifi_ssid, pw);
        memset(pw, 0, sizeof(pw));
    }
}

void app_settings_apply_bt(bool on)
{
    g_settings.bt_on = on;
    settings_save();
    wd_conn_bt_set_enabled(on);
    /* the toggle used to enable the radio and never advertise, so there was nothing
     * for a phone to find - start the ANCS service so the watch is discoverable */
    if (on) {
        wd_ancs_start();
    }
    app_settings_rebuild();
}

static void bt_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    app_settings_apply_bt(lv_obj_has_state(sw, LV_STATE_CHECKED));
}

static void pair_cb(lv_event_t *e)
{
    (void)e;
    if (!g_settings.bt_on) {
        g_settings.bt_on = true;
        settings_save();
        wd_conn_bt_set_enabled(true);
    }
    wd_ancs_pair_now();
    app_settings_rebuild();
}

static void open_hermes_cb(lv_event_t *e)
{
    (void)e;
    s_page = PG_HERMES;
    app_settings_rebuild();
}

static void open_wifi_page(lv_event_t *e)
{
    (void)e;
    s_page = PG_WIFI;
    app_settings_rebuild();
}

static void h24_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    g_settings.use_24h = lv_obj_has_state(sw, LV_STATE_CHECKED);
    settings_save();
}

static void secs_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    g_settings.show_seconds = lv_obj_has_state(sw, LV_STATE_CHECKED);
    settings_save();
}

static void vibe_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target_obj(e);
    g_settings.vibe_on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    settings_save();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_DOUBLE);   /* so the switch proves itself */
    }
}

static lv_obj_t *s_vibe_val;

static void vibe_level_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    g_settings.vibe_pct = (uint8_t)v;
    wd_motor_set_level((uint8_t)v);      /* live, so the slider can be felt */
    if (s_vibe_val) {
        lv_label_set_text_fmt(s_vibe_val, "%d%%", v);
    }
}

static void vibe_level_saved_cb(lv_event_t *e)
{
    (void)e;
    settings_save();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_DOUBLE);   /* play the chosen strength once */
    }
}

static lv_obj_t *s_sens_val;

static void sens_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    g_settings.wake_sens = (uint8_t)v;
    if (s_sens_val) {
        lv_label_set_text_fmt(s_sens_val, "%d\xc2\xb0", wd_motion_wake_degrees());
    }
}

static void sens_saved_cb(lv_event_t *e)
{
    (void)e;
    settings_save();
}

static void sto_cb(lv_event_t *e)
{
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    g_settings.screen_to = (uint8_t)v;
    settings_save();
    app_settings_rebuild();
}

static void face_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    g_settings.face = (uint8_t)idx;
    settings_save();
    ui_set_face(idx, true);
}

static void tz_cb(lv_event_t *e)
{
    int delta = (int)(intptr_t)lv_event_get_user_data(e);
    g_settings.tz_offset_min += delta;
    settings_save();
    app_settings_rebuild();
}

static lv_obj_t *switch_at(lv_obj_t *parent, int y, bool on, lv_event_cb_t cb)
{
    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_set_pos(sw, 306, y + 13);
    lv_obj_set_size(sw, 78, 50);   /* 34 px was under the 44 px touch minimum */
    lv_obj_set_style_bg_color(sw, lv_color_hex(C_TILE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(C_ACC), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

static lv_obj_t *chip_at(lv_obj_t *parent, const char *text, int x, int y, int w,
                         lv_event_cb_t cb, void *ud, bool active)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, 56);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 28, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(active ? C_ACC : C_TILE), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    }
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(active ? 0x000000 : C_FG), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* ---------------- pages ---------------- */

static lv_obj_t *s_bright_val;

static void bright_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    ui_set_brightness((uint8_t)v);
    lv_label_set_text_fmt(s_bright_val, "%d%%", v);
}

static void bright_saved_cb(lv_event_t *e)
{
    (void)e;
    settings_save();
}

static void build_main(lv_obj_t *p)
{
    lv_obj_t *sc = scroll_area(p, 104);
    s_scroll = sc;
    int y = 0;

    /* brightness */
    row_label(sc, "Brightness", y, false);
    s_bright_val = lv_label_create(sc);
    lv_obj_set_style_text_font(s_bright_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_bright_val, lv_color_hex(C_FG), 0);
    lv_label_set_text_fmt(s_bright_val, "%d%%", g_settings.brightness);
    lv_obj_align(s_bright_val, LV_ALIGN_TOP_RIGHT, -28, y + 26);   /* level with the label, not above it */
    lv_obj_t *sl = lv_slider_create(sc);
    lv_obj_set_width(sl, 354);
    lv_obj_set_pos(sl, 28, y + 58);
    lv_obj_set_height(sl, 22);   /* a 4 px track is unhittable on this glass */
    lv_obj_set_ext_click_area(sl, 14);   /* 22 + 28 = a 50 px finger target, thin visuals */
    lv_slider_set_range(sl, 10, 100);
    lv_slider_set_value(sl, g_settings.brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(sl, lv_color_hex(C_TILE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACC), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACC), LV_PART_KNOB);
    lv_obj_add_event_cb(sl, bright_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, bright_saved_cb, LV_EVENT_RELEASED, NULL);
    y += 92;

    /* face */
    row_label(sc, "Watch face", y, false);
    for (int i = 0; i < WATCH_FACE_COUNT; i++) {
        const char *n = (i == 0) ? "Digital" : (i == 1) ? "Analog" : "System";
        chip_at(sc, n, 28 + i * 118, y + 56, 110,
                face_cb, (void *)(intptr_t)i, g_settings.face == i);
    }
    y += 120;   /* label on top, chips underneath */

    /* switches */
    row_label(sc, "24-hour clock", y, false);
    switch_at(sc, y, g_settings.use_24h, h24_cb);
    y += 76;

    row_label(sc, "Seconds on face", y, false);
    switch_at(sc, y, g_settings.show_seconds, secs_cb);
    y += 76;

    /* The motor does work: the timer's long buzz is felt even though GPIO18 is missing
     * from the published pin table. Short 40 ms pulses were simply below the point where
     * a coin motor spins up, which is why notifications seemed silent. */
    row_label(sc, "Vibration", y, false);
    switch_at(sc, y, g_settings.vibe_on, vibe_cb);
    y += 80;

    /* buzz strength */
    row_label(sc, "Buzz strength", y, false);
    s_vibe_val = lv_label_create(sc);
    lv_obj_set_style_text_font(s_vibe_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_vibe_val, lv_color_hex(C_FG), 0);
    lv_label_set_text_fmt(s_vibe_val, "%d%%", g_settings.vibe_pct);
    lv_obj_align(s_vibe_val, LV_ALIGN_TOP_RIGHT, -28, y + 26);
    {
        lv_obj_t *vs = lv_slider_create(sc);
        lv_obj_set_width(vs, 354);
        lv_obj_set_pos(vs, 28, y + 58);
        lv_obj_set_height(vs, 22);
        lv_obj_set_ext_click_area(vs, 14);
        lv_slider_set_range(vs, 0, 100);
        lv_slider_set_value(vs, g_settings.vibe_pct, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(vs, lv_color_hex(C_TILE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(vs, lv_color_hex(C_ACC), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(vs, lv_color_hex(C_ACC), LV_PART_KNOB);
        lv_obj_add_event_cb(vs, vibe_level_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(vs, vibe_level_saved_cb, LV_EVENT_RELEASED, NULL);
    }
    y += 92;

    /* the number shown is the wrist rotation this setting ignores: 60 deg is a
     * deliberate turn, 15 deg is almost any movement */
    row_label(sc, "Wake sensitivity", y, false);
    s_sens_val = lv_label_create(sc);
    lv_obj_set_style_text_font(s_sens_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_sens_val, lv_color_hex(C_FG), 0);
    lv_label_set_text_fmt(s_sens_val, "%d\xc2\xb0", wd_motion_wake_degrees());
    lv_obj_align(s_sens_val, LV_ALIGN_TOP_RIGHT, -28, y + 26);
    {
        lv_obj_t *ss = lv_slider_create(sc);
        lv_obj_set_width(ss, 354);
        lv_obj_set_pos(ss, 28, y + 58);
        lv_obj_set_height(ss, 22);
        lv_obj_set_ext_click_area(ss, 14);
        lv_slider_set_range(ss, 0, 100);
        lv_slider_set_value(ss, g_settings.wake_sens, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(ss, lv_color_hex(C_TILE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(ss, lv_color_hex(C_ACC), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(ss, lv_color_hex(C_ACC), LV_PART_KNOB);
        lv_obj_add_event_cb(ss, sens_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(ss, sens_saved_cb, LV_EVENT_RELEASED, NULL);
    }
    y += 92;

    /* screen timeout */
    row_label(sc, "Screen timeout", y, false);
    chip_at(sc, "5s",  28, y + 56, 100, sto_cb, (void *)(intptr_t)0, g_settings.screen_to == 0);
    chip_at(sc, "15s", 142, y + 56, 100, sto_cb, (void *)(intptr_t)1, g_settings.screen_to == 1);
    chip_at(sc, "Off", 256, y + 56, 100, sto_cb, (void *)(intptr_t)2, g_settings.screen_to == 2);
    y += 120;

    /* wifi */
    row_label(sc, "Wi-Fi", y, false);
    if (wd_conn_wifi_connected()) {
        lv_obj_t *st = lv_label_create(sc);
        lv_obj_set_style_text_font(st, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(st, lv_color_hex(0x6BE585), 0);
        lv_label_set_text(st, wd_conn_wifi_ip());
        lv_obj_set_pos(st, 132, y + 26);   /* clear of the 28 px label at x=28 */
    }
    switch_at(sc, y, g_settings.wifi_on, wifi_cb);
    chip_at(sc, "Networks", 28, y + 46, 150, open_wifi_page, NULL, false);
    if (g_settings.wifi_ssid[0]) {
        lv_obj_t *ss = lv_label_create(sc);
        lv_obj_set_style_text_font(ss, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(ss, lv_color_hex(C_DIM), 0);
        lv_label_set_text(ss, g_settings.wifi_ssid);
        lv_obj_set_pos(ss, 192, y + 64);
    }
    y += 108;

    /* bluetooth */
    row_label(sc, "Bluetooth", y, false);
    switch_at(sc, y, g_settings.bt_on, bt_cb);
    y += 76;

    /* pairing */
    row_label(sc, "Pair phone", y, false);
    {
        char st[32];
        snprintf(st, sizeof(st), "%s", wd_ancs_state_name());
        chip_at(sc, st, 232, y + 5, 116, pair_cb, NULL, strcmp(st, "advertising") == 0);
    }
    y += 58;

    /* hermes endpoint: the 28 px label and a 56 px chip no longer share a line */
    row_label(sc, "Hermes notes", y, false);
    chip_at(sc, g_settings.hermes_url[0] ? "Endpoint set" : "Not set",
            28, y + 62, 190, open_hermes_cb, NULL, g_settings.hermes_url[0] != 0);
    y += 130;

    /* time zone */
    row_label(sc, "Time zone", y, false);
    char tzbuf[16];
    snprintf(tzbuf, sizeof(tzbuf), "%+d:%02d", g_settings.tz_offset_min / 60,
             abs(g_settings.tz_offset_min % 60));
    lv_obj_t *tz = lv_label_create(sc);
    lv_obj_set_style_text_font(tz, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(tz, lv_color_hex(C_ACC), 0);
    lv_label_set_text(tz, tzbuf);
    lv_obj_set_pos(tz, 28, y + 68);    /* under the label, beside its two chips */
    chip_at(sc, "-1h", 118, y + 62, 84, tz_cb, (void *)(intptr_t)-60, false);
    chip_at(sc, "+1h", 214, y + 62, 84, tz_cb, (void *)(intptr_t)60, false);
    y += 130;

    /* Do NOT resize the container to the content: a container as tall as its
     * children has nothing to scroll, so the page could only move by scrolling the
     * whole shell (header included). Keep the viewport height and let the children
     * overflow - that is what gives the list a real scroll range. */
    (void)y;
}

/* ---- link status ---- */

static lv_obj_t *s_link_state, *s_link_ip;

static void link_poll_cb(lv_timer_t *t)
{
    if (!s_parent || !lv_obj_is_valid(s_parent)) {
        lv_timer_delete(t);
        s_poll = NULL;
        return;
    }
    if (s_page != PG_LINK || !s_link_state || !lv_obj_is_valid(s_link_state)) {
        return;
    }
    const char *txt = wd_conn_wifi_state_text();
    if (strcmp(lv_label_get_text(s_link_state), txt)) {
        lv_label_set_text(s_link_state, txt);
        lv_obj_set_style_text_color(s_link_state,
            lv_color_hex(wd_conn_wifi_connected() ? 0x35D07F
                        : (wd_conn_wifi_state() == WD_WIFI_FAILED ? 0xFF5A5A : C_ACC)), 0);
    }
    const char *ip = wd_conn_wifi_ip();
    if (s_link_ip && strcmp(lv_label_get_text(s_link_ip), ip)) {
        lv_label_set_text(s_link_ip, ip);
    }
}

static void link_done_cb(lv_event_t *e)
{
    (void)e;
    s_page = PG_WIFI;
    app_settings_rebuild();
}

static void link_retry_cb(lv_event_t *e)
{
    (void)e;
    char pw[80] = {0};
    settings_get_wifi_password(pw, sizeof(pw));
    wd_conn_wifi_join(s_pending_ssid, pw);
    app_settings_rebuild();
}

static void build_link(lv_obj_t *parent)
{
    lv_obj_t *sl = lv_obj_create(parent);
    lv_obj_remove_style_all(sl);
    lv_obj_set_size(sl, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(sl, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *ssid = lv_label_create(sl);
    lv_obj_set_style_text_font(ssid, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(ssid, lv_color_hex(C_FG), 0);
    lv_label_set_text(ssid, s_pending_ssid);
    lv_obj_align(ssid, LV_ALIGN_TOP_MID, 0, 150);

    s_link_state = lv_label_create(sl);
    lv_obj_set_style_text_font(s_link_state, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_link_state, lv_color_hex(C_ACC), 0);
    lv_label_set_text(s_link_state, wd_conn_wifi_state_text());
    lv_obj_align(s_link_state, LV_ALIGN_TOP_MID, 0, 200);

    s_link_ip = lv_label_create(sl);
    lv_obj_set_style_text_font(s_link_ip, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_link_ip, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_link_ip, wd_conn_wifi_ip());
    lv_obj_align(s_link_ip, LV_ALIGN_TOP_MID, 0, 244);

    chip_at(sl, "Retry", 44, 320, 130, link_retry_cb, NULL, false);
    chip_at(sl, "Done", 236, 320, 130, link_done_cb, NULL, true);

    static uint32_t seen_gen;
    (void)seen_gen;
    s_poll = lv_timer_create(link_poll_cb, 400, NULL);
}

/* ---- wifi list ---- */

static void ap_cb(lv_event_t *e)
{
    const char *ssid = (const char *)lv_event_get_user_data(e);
    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    s_page = PG_PASS;
    app_settings_rebuild();
}

static void forget_cb(lv_event_t *e)
{
    (void)e;
    g_settings.wifi_ssid[0] = '\0';
    settings_set_wifi_password("");
    settings_save();
    app_settings_rebuild();
}

static void scan_cb(lv_event_t *e)
{
    (void)e;
    if (!wd_conn_wifi_enabled()) {
        g_settings.wifi_on = true;
        settings_save();
        wd_conn_wifi_note_use();
        wd_conn_wifi_set_enabled(true);
    }
    wd_conn_scan_start();
    app_settings_rebuild();
}

static void wifi_poll_cb(lv_timer_t *t)
{
    static uint32_t seen;
    if (!s_parent || !lv_obj_is_valid(s_parent)) {
        lv_timer_delete(t);
        return;
    }
    if (s_page != PG_WIFI) {
        return;
    }
    uint32_t g = wd_conn_scan_generation();
    if (g != seen) {
        seen = g;
        app_settings_rebuild();
    }
}

static void build_wifi(lv_obj_t *p)
{
    lv_obj_t *sc = scroll_area(p, 104);
    s_scroll = sc;
    int y = 0;

    /* status */
    lv_obj_t *st = lv_label_create(sc);
    lv_obj_set_style_text_font(st, &lv_font_montserrat_14, 0);
    if (wd_conn_wifi_connected()) {
        lv_obj_set_style_text_color(st, lv_color_hex(0x6BE585), 0);
        lv_label_set_text_fmt(st, "connected to %s  %s  %d dBm",
                              g_settings.wifi_ssid, wd_conn_wifi_ip(), wd_conn_wifi_rssi());
    } else if (!g_settings.wifi_on) {
        lv_obj_set_style_text_color(st, lv_color_hex(C_DIM), 0);
        lv_label_set_text(st, "Wi-Fi is off");
    } else {
        lv_obj_set_style_text_color(st, lv_color_hex(0xFFB020), 0);
        lv_label_set_text(st, "not connected");
    }
    lv_obj_set_pos(st, 28, y);
    lv_obj_set_width(st, 300);
    lv_label_set_long_mode(st, LV_LABEL_LONG_DOT);

    chip_at(sc, wd_conn_scan_busy() ? "Scanning" : "Scan", 320, y - 8, 62,
            scan_cb, NULL, false);
    y += 40;

    if (g_settings.wifi_ssid[0]) {
        chip_at(sc, "Forget network", 28, y, 150, forget_cb, NULL, false);
        y += 56;
    }

    wd_ap_t aps[WD_SCAN_MAX];
    int n = wd_conn_scan_results(aps, WD_SCAN_MAX);
    if (n == 0) {
        lv_obj_t *l = lv_label_create(sc);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
        lv_label_set_text(l, wd_conn_scan_busy() ? "scanning..." : "tap Scan to find networks");
        lv_obj_set_pos(l, 28, y + 8);
    }
    for (int i = 0; i < n; i++) {
        lv_obj_t *row = lv_obj_create(sc);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 354, 62);
        lv_obj_set_pos(row, 28, y);
        lv_obj_set_style_radius(row, 16, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_TILE), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, ap_cb, LV_EVENT_CLICKED, strdup(aps[i].ssid));

        lv_obj_t *l = lv_label_create(row);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_FG), 0);
        lv_label_set_text(l, aps[i].ssid);
        lv_obj_set_width(l, 240);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(l, 16, 8);

        lv_obj_t *r = lv_label_create(row);
        lv_obj_set_style_text_font(r, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(r, lv_color_hex(C_DIM), 0);
        lv_label_set_text_fmt(r, "%d dBm%s", aps[i].rssi, aps[i].auth ? "" : "  open");
        lv_obj_set_pos(r, 16, 34);

        y += 70;
    }
    lv_obj_set_height(sc, y + 20);

    if (!s_poll) {
        s_poll = lv_timer_create(wifi_poll_cb, 500, NULL);
    }
}

/* ---- password ---- */

static lv_obj_t *s_ta;
static lv_obj_t *s_kb;
static lv_obj_t *s_join_note;

static void join_cb(lv_event_t *e)
{
    (void)e;
    const char *pw = lv_textarea_get_text(s_ta);
    esp_err_t err = wd_conn_wifi_join(s_pending_ssid, pw);
    if (err == ESP_OK) {
        /* svc_conn saves the credentials once the join succeeds; saving here on
         * the attempt is what let a bad join overwrite a working network */
        g_settings.wifi_on = true;
        settings_save();
        ESP_LOGI(TAG, "join requested for %s", s_pending_ssid);
        /* stay on a live status page: "back to the list and nothing happens" reads
         * as a dead button even when the radio is working */
        s_page = PG_LINK;
        app_settings_rebuild();
    } else if (s_join_note) {
        lv_label_set_text_fmt(s_join_note, "%s", esp_err_to_name(err));
    }
}

static void kb_ready_cb(lv_event_t *e)
{
    (void)e;
    join_cb(e);
}

static void build_pass(lv_obj_t *p)
{
    lv_obj_t *name = lv_label_create(p);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(name, lv_color_hex(C_FG), 0);
    lv_label_set_text(name, s_pending_ssid);
    lv_obj_align(name, LV_ALIGN_TOP_MID, 0, 96);

    s_ta = lv_textarea_create(p);
    lv_obj_set_size(s_ta, 354, 56);
    lv_obj_align(s_ta, LV_ALIGN_TOP_MID, 0, 124);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_password_mode(s_ta, true);
    lv_textarea_set_placeholder_text(s_ta, "password");
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(s_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(C_FG), 0);
    lv_obj_set_style_border_width(s_ta, 0, 0);
    lv_obj_set_style_radius(s_ta, 14, 0);

    s_join_note = lv_label_create(p);
    lv_obj_set_style_text_font(s_join_note, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_join_note, lv_color_hex(0xFF6B6B), 0);
    lv_label_set_text(s_join_note, "");
    lv_obj_align(s_join_note, LV_ALIGN_TOP_MID, 0, 186);

    chip_at(p, "Connect", 137, 190, 136, join_cb, NULL, true);

    s_kb = lv_keyboard_create(p);
    lv_obj_set_size(s_kb, 410, 244);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_ta);
    lv_obj_add_event_cb(s_kb, kb_ready_cb, LV_EVENT_READY, NULL);
}

/* QA hook: choose the network and the page, but build nothing here - the caller
 * opens the app through the normal locked path. */
static bool s_keep_page;

void app_settings_preset_link(const char *ssid)
{
    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    s_page = PG_LINK;
    s_keep_page = true;
}

void app_settings_preset_pass(const char *ssid)
{
    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    s_page = PG_PASS;
    s_keep_page = true;   /* create() would otherwise reset us to the main list */
}

/* ---- hermes endpoint ---- */

static lv_obj_t *s_url_ta, *s_tok_ta;

static void hermes_save(void)
{
    const char *url = lv_textarea_get_text(s_url_ta);
    const char *tok = lv_textarea_get_text(s_tok_ta);
    snprintf(g_settings.hermes_url, sizeof(g_settings.hermes_url), "%s", url);
    settings_set_hermes_token(tok);
    settings_save();
    ESP_LOGI(TAG, "endpoint saved");
}

static void hermes_done_cb(lv_event_t *e)
{
    (void)e;
    hermes_save();
    s_page = PG_MAIN;
    app_settings_rebuild();
}

static void focus_cb(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target_obj(e);
    lv_keyboard_set_textarea(s_kb, ta);
}

static lv_obj_t *field(lv_obj_t *p, int y, const char *placeholder, const char *value,
                       bool secret)
{
    lv_obj_t *ta = lv_textarea_create(p);
    lv_obj_set_size(ta, 354, 54);
    lv_obj_set_pos(ta, 28, y);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, secret);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_text(ta, value ? value : "");
    lv_obj_set_style_bg_color(ta, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(C_FG), 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 14, 0);
    lv_obj_add_event_cb(ta, focus_cb, LV_EVENT_FOCUSED, NULL);
    return ta;
}

static void build_hermes(lv_obj_t *p)
{
    lv_obj_t *hint = lv_label_create(p);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(hint, "where recordings are sent");
    lv_obj_set_pos(hint, 28, 92);

    char tok[96] = {0};
    settings_get_hermes_token(tok, sizeof(tok));

    s_url_ta = field(p, 114, "http://host:8766/notes/v1", g_settings.hermes_url, false);
    s_tok_ta = field(p, 178, "device token", tok, true);
    memset(tok, 0, sizeof(tok));

    chip_at(p, "Save", 28, 244, 110, hermes_done_cb, NULL, true);

    s_kb = lv_keyboard_create(p);
    lv_obj_set_size(s_kb, 410, 240);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_kb, s_url_ta);
    lv_obj_add_event_cb(s_kb, hermes_done_cb, LV_EVENT_READY, NULL);
}

/* ---------------- entry ---------------- */

void app_settings_rebuild(void)
{
    if (!s_parent || !lv_obj_is_valid(s_parent)) {
        return;   /* the page was deleted: nothing left to rebuild */
    }
    if (s_poll) {
        lv_timer_delete(s_poll);
        s_poll = NULL;
    }
    int keep_scroll = 0;
    if (s_scroll) {
        keep_scroll = (int)lv_obj_get_scroll_y(s_scroll);
    }
    lv_obj_clean(s_parent);
    s_scroll = NULL;
    s_ta = NULL;
    s_kb = NULL;
    s_url_ta = NULL;
    s_tok_ta = NULL;
    s_join_note = NULL;

    switch (s_page) {
    case PG_WIFI:
        header(s_parent, "WI-FI");
        build_wifi(s_parent);
        break;
    case PG_PASS:
        header(s_parent, "PASSWORD");
        build_pass(s_parent);
        break;
    case PG_LINK:
        header(s_parent, "WI-FI");
        build_link(s_parent);
        break;
    case PG_HERMES:
        header(s_parent, "HERMES");
        build_hermes(s_parent);
        break;
    default:
        header(s_parent, "SETTINGS");
        build_main(s_parent);
        break;
    }

    /* the page content is created after the header, so it would paint on top;
     * raise the header once everything else exists */
    if (s_header) {
        lv_obj_move_foreground(s_header);
        /* LVGL only redraws invalidated areas, so scrolling the list would leave
         * its rows drawn over the header unless the header is invalidated too */
        if (s_scroll) {
            lv_obj_add_event_cb(s_scroll, header_invalidate_cb, LV_EVENT_SCROLL, NULL);
        }
    }

    if (keep_scroll > 0 && s_scroll) {
        lv_obj_update_layout(s_scroll);
        lv_obj_scroll_to_y(s_scroll, keep_scroll, LV_ANIM_OFF);
        ESP_LOGI(TAG, "restored scroll %d (now %d)", keep_scroll,
                 (int)lv_obj_get_scroll_y(s_scroll));
    } else {
        ESP_LOGI(TAG, "scroll not restored: keep=%d scroll_obj=%p", keep_scroll,
                 (void *)s_scroll);
    }
}

static void settings_on_delete(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s_root) {
        return;   /* a stale page finishing its delete */
    }
    s_root = NULL;
    /* The page is deleted on every app switch. Without this the statics pointed at
     * freed objects and the next rebuild cleaned freed memory, which spins inside
     * lv_obj_invalidate forever. */
    if (s_poll) {
        lv_timer_delete(s_poll);
        s_poll = NULL;
    }
    s_parent = s_scroll = s_header = s_bright_val = NULL;
    s_link_state = s_link_ip = NULL;
    s_ta = s_kb = s_join_note = NULL;
    s_url_ta = s_tok_ta = NULL;
}

void app_settings_create(lv_obj_t *parent)
{
    lv_obj_add_event_cb(parent, settings_on_delete, LV_EVENT_DELETE, NULL);
    s_root = parent;
    /* s_page survives between opens on purpose: the back button walks pages */
    s_parent = parent;
    if (s_keep_page) {
        s_keep_page = false;
    } else {
        s_page = PG_MAIN;
    }
    app_settings_rebuild();
}
