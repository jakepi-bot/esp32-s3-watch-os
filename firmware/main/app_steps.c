#include <stdio.h>
#include "lvgl.h"
#include "apps.h"
#include "ui.h"
#include "svc_steps.h"

#define C_BG   0x000000
#define C_FG   0xF2F5FF
#define C_DIM  0x8A93A6
#define C_ACC  0x00D1FF
#define C_TILE 0x1A1D24

static lv_obj_t *s_num, *s_live, *s_sub, *s_reset, *s_week_box, *s_week_lbl;
static bool s_week;
static lv_timer_t *s_tick_timer;
static lv_obj_t *s_page;   /* this screen's root, to tell an old delete from the live one */

static void cleanup_guard(lv_obj_t *parent, lv_event_cb_t cb)
{
    lv_obj_add_event_cb(parent, cb, LV_EVENT_DELETE, NULL);
}

static void on_delete(lv_event_t *e)
{
    /* the previous page is deleted asynchronously, so a late delete must not wipe
     * the pointers the new page has already installed */
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    if (s_tick_timer) {
        lv_timer_delete(s_tick_timer);
        s_tick_timer = NULL;
    }
    s_num = s_live = s_sub = s_reset = s_week_box = s_week_lbl = NULL;
}

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_back();
}

static void reset_cb(lv_event_t *e)
{
    (void)e;
    svc_steps_reset();
    if (s_num) {
        lv_label_set_text(s_num, "0");
    }
}

static void tick_cb(lv_timer_t *t)
{
    /* Never write into a label that may have been deleted with its screen: a
     * stale pointer here walks a freed object tree inside lv_obj_invalidate and
     * hangs the LVGL task. Self-delete instead. */
    if (!s_num || !lv_obj_is_valid(s_num)) {
        lv_timer_delete(t);
        s_tick_timer = NULL;
        s_num = s_live = NULL;
        return;
    }
    char b[24];
    snprintf(b, sizeof(b), "%u", (unsigned)svc_steps_today());
    lv_label_set_text(s_num, b);
    /* the live jolt is what tells a wearer (and me) whether the accelerometer is
     * actually seeing movement; a dead 0 here means the IMU, not the counter */
    if (s_live) {
        snprintf(b, sizeof(b), "motion %d mg", svc_steps_delta_mg());
        lv_label_set_text(s_live, b);
    }
}

/* Seven bars, today last. Heights are relative to the best day of the week so a
 * quiet week still reads as a shape instead of seven invisible stubs. */
static void build_week(void)
{
    if (!s_week_box || !lv_obj_is_valid(s_week_box)) {
        return;
    }
    lv_obj_clean(s_week_box);

    uint32_t v[7] = {0};
    int n = svc_steps_history(v, 7);
    uint32_t max = 1;
    for (int i = 0; i < n; i++) {
        if (v[i] > max) {
            max = v[i];
        }
    }
    const int bw = 38, gap = 9, base = 210, maxh = 150;
    int x = 41;
    static const char *days[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    for (int i = 0; i < n; i++) {
        int h = (int)((v[i] * (uint32_t)maxh) / max);
        if (h < 6) {
            h = 6;                     /* a zero day still shows a baseline */
        }
        lv_obj_t *bar = lv_obj_create(s_week_box);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, bw, h);
        lv_obj_set_pos(bar, x, base - h);
        lv_obj_set_style_radius(bar, 8, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(i == n - 1 ? C_ACC : C_TILE), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);

        lv_obj_t *num = lv_label_create(s_week_box);
        lv_obj_set_style_text_font(num, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(num, lv_color_hex(C_DIM), 0);
        lv_label_set_text_fmt(num, "%u", (unsigned)v[i]);
        lv_obj_set_pos(num, x - 4, base + 6);

        lv_obj_t *d = lv_label_create(s_week_box);
        lv_obj_set_style_text_font(d, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(d, lv_color_hex(i == n - 1 ? C_FG : C_DIM), 0);
        lv_label_set_text(d, days[(i + 7 - (n - 1)) % 7]);
        lv_obj_set_pos(d, x - 2, base + 28);
        x += bw + gap;
    }
}

static void week_cb(lv_event_t *e)
{
    (void)e;
    s_week = !s_week;
    lv_label_set_text(s_week_lbl, s_week ? "Today" : "Week");
    if (s_week) {
        if (s_num) lv_obj_add_flag(s_num, LV_OBJ_FLAG_HIDDEN);
        if (s_sub) lv_obj_add_flag(s_sub, LV_OBJ_FLAG_HIDDEN);
        if (s_live) lv_obj_add_flag(s_live, LV_OBJ_FLAG_HIDDEN);
        if (s_reset) lv_obj_add_flag(s_reset, LV_OBJ_FLAG_HIDDEN);
        build_week();
        lv_obj_remove_flag(s_week_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_week_box, LV_OBJ_FLAG_HIDDEN);
        if (s_num) lv_obj_remove_flag(s_num, LV_OBJ_FLAG_HIDDEN);
        if (s_sub) lv_obj_remove_flag(s_sub, LV_OBJ_FLAG_HIDDEN);
        if (s_live) lv_obj_remove_flag(s_live, LV_OBJ_FLAG_HIDDEN);
        if (s_reset) lv_obj_remove_flag(s_reset, LV_OBJ_FLAG_HIDDEN);
    }
}

void app_steps_create(lv_obj_t *parent)
{
    cleanup_guard(parent, on_delete);
    s_page = parent;

    lv_obj_t *back = lv_obj_create(parent);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, 64, 64);
    lv_obj_set_pos(back, 22, 26);   /* clear of the glass corner arc */
    lv_obj_set_style_radius(back, 32, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *chev = lv_label_create(back);
    lv_obj_set_style_text_font(chev, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(chev, lv_color_hex(C_FG), 0);
    lv_label_set_text(chev, LV_SYMBOL_LEFT);
    lv_obj_center(chev);

    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "STEPS");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);
    s_week = false;

    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, 110, 48);
    lv_obj_set_pos(chip, 273, 34);      /* inside R104 at this height */
    lv_obj_set_style_radius(chip, 24, 0);
    lv_obj_set_style_bg_color(chip, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(chip, week_cb, LV_EVENT_CLICKED, NULL);
    s_week_lbl = lv_label_create(chip);
    lv_obj_set_style_text_font(s_week_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_week_lbl, lv_color_hex(C_ACC), 0);
    lv_label_set_text(s_week_lbl, "Week");
    lv_obj_center(s_week_lbl);

    s_week_box = lv_obj_create(parent);
    lv_obj_remove_style_all(s_week_box);
    lv_obj_set_size(s_week_box, 410, 300);
    lv_obj_set_pos(s_week_box, 0, 150);
    lv_obj_add_flag(s_week_box, LV_OBJ_FLAG_HIDDEN);

    s_num = lv_label_create(parent);
    lv_obj_set_style_text_font(s_num, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_num, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_num, "0");
    lv_obj_align(s_num, LV_ALIGN_TOP_MID, 0, 150);

    lv_obj_t *sub = lv_label_create(parent);
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(C_DIM), 0);
    lv_label_set_text(sub, "today");
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 220);
    s_sub = sub;

    s_live = lv_label_create(parent);
    lv_obj_set_style_text_font(s_live, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_live, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_live, "0 mg");
    lv_obj_align(s_live, LV_ALIGN_TOP_MID, 0, 300);

    lv_obj_t *rst = lv_obj_create(parent);
    lv_obj_remove_style_all(rst);
    lv_obj_set_size(rst, 160, 56);
    lv_obj_set_pos(rst, 125, 350);
    lv_obj_set_style_radius(rst, 28, 0);
    lv_obj_set_style_bg_color(rst, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(rst, LV_OPA_COVER, 0);
    lv_obj_add_flag(rst, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(rst, reset_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rl = lv_label_create(rst);
    lv_obj_set_style_text_font(rl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(rl, lv_color_hex(C_FG), 0);
    lv_label_set_text(rl, "Reset");
    lv_obj_center(rl);
    s_reset = rst;

    s_tick_timer = lv_timer_create(tick_cb, 250, NULL);
}
