#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "apps.h"
#include "settings.h"
#include "ui.h"
#include "watch_drivers.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414

#define LAPS_MAX 6

static lv_obj_t *s_time, *s_start_lbl, *s_start_btn, *s_lap_list;
static lv_timer_t *s_tick;
static lv_obj_t *s_page;
static int64_t s_base_us;      /* elapsed before the current run */
static int64_t s_started_us;
static bool s_running;
static int64_t s_laps[LAPS_MAX];
static int s_lap_count;

static int64_t elapsed_us(void)
{
    if (!s_running) {
        return s_base_us;
    }
    return s_base_us + (esp_timer_get_time() - s_started_us);
}

static void fmt_time(int64_t us, char *out, size_t n)
{
    int64_t cs = us / 10000;               /* centiseconds */
    int64_t h = cs / 360000;
    int64_t m = (cs / 6000) % 60;
    int64_t s = (cs / 100) % 60;
    int64_t c = cs % 100;
    if (h > 0) {
        snprintf(out, n, "%lld:%02lld:%02lld", (long long)h, (long long)m, (long long)s);
    } else {
        snprintf(out, n, "%02lld:%02lld.%02lld", (long long)m, (long long)s, (long long)c);
    }
}

static void rebuild_laps(void)
{
    if (!s_lap_list) {
        return;
    }
    lv_obj_clean(s_lap_list);
    for (int i = 0; i < s_lap_count; i++) {
        char buf[24];
        int64_t v = s_laps[i];
        int64_t prev = (i + 1 < s_lap_count) ? s_laps[i + 1] : 0;
        fmt_time(v - prev, buf, sizeof(buf));
        lv_obj_t *l = lv_label_create(s_lap_list);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(i == 0 ? C_ACC : C_DIM), 0);
        lv_label_set_text_fmt(l, "lap %d   %s", s_lap_count - i, buf);
        lv_obj_set_pos(l, 0, i * 26);
    }
}

static void tick_cb(lv_timer_t *t)
{
    if (!s_time || !lv_obj_is_valid(s_time)) {
        lv_timer_delete(t);
        s_tick = NULL;
        return;
    }
    char buf[24];
    fmt_time(elapsed_us(), buf, sizeof(buf));
    lv_label_set_text(s_time, buf);
}

static void start_stop_cb(lv_event_t *e)
{
    (void)e;
    if (s_running) {
        s_base_us = elapsed_us();
        s_running = false;
        lv_label_set_text(s_start_lbl, "Start");
        lv_obj_set_style_bg_color(s_start_btn, lv_color_hex(C_ACC), 0);
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_TAP);
        }
    } else {
        s_started_us = esp_timer_get_time();
        s_running = true;
        lv_label_set_text(s_start_lbl, "Stop");
        lv_obj_set_style_bg_color(s_start_btn, lv_color_hex(0xFF6B6B), 0);
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_TAP);
        }
    }
}

static void lap_reset_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target_obj(e);
    if (s_running || s_base_us > 0) {
        if (s_lap_count < LAPS_MAX) {
            s_laps[s_lap_count++] = elapsed_us();
        } else {
            memmove(&s_laps[1], &s_laps[0], sizeof(int64_t) * (LAPS_MAX - 1));
            s_laps[LAPS_MAX - 1] = elapsed_us();
        }
        rebuild_laps();
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_TAP);
        }
        return;
    }
    (void)btn;
}

static void reset_cb(lv_event_t *e)
{
    (void)e;
    s_running = false;
    s_base_us = 0;
    s_started_us = 0;
    s_lap_count = 0;
    lv_label_set_text(s_time, "00:00.00");
    lv_label_set_text(s_start_lbl, "Start");
    lv_obj_set_style_bg_color(s_start_btn, lv_color_hex(C_ACC), 0);
    rebuild_laps();
}

/* ui_open_app() empties the app container with lv_obj_clean(), which deletes the
 * children but never the container itself - so a delete handler on `parent` never
 * fires and the LVGL timer would keep running against freed labels. This tiny child
 * is guaranteed to be deleted, which is what tears the timer down. */
static void cleanup_guard(lv_obj_t *parent, lv_event_cb_t cb)
{
    lv_obj_t *g = lv_obj_create(parent);
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, 1, 1);
    lv_obj_add_event_cb(g, cb, LV_EVENT_DELETE, NULL);
}

static void on_delete(lv_event_t *e)
{
    /* ignore a late delete of a page that has already been replaced */
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    if (s_tick) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    s_time = s_start_lbl = s_start_btn = s_lap_list = NULL;
}

static lv_obj_t *round_btn(lv_obj_t *p, const char *text, int x, int y, int w, int h,
                           uint32_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    /* Text used to be black unconditionally, which made Lap and Reset - dark tiles
     * on a black page - almost invisible. Pick by background luminance. */
    uint32_t lum = (((bg >> 16) & 0xFF) * 299 + ((bg >> 8) & 0xFF) * 587 + (bg & 0xFF) * 114) / 1000;
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(lum > 128 ? 0x000000 : 0xF2F4F8), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

void app_stopwatch_create(lv_obj_t *parent)
{
    s_running = false;
    s_base_us = 0;
    s_started_us = 0;
    s_lap_count = 0;
    cleanup_guard(parent, on_delete);
    s_page = parent;

    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "STOPWATCH");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);

    s_time = lv_label_create(parent);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_time, "00:00.00");
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 96);

    s_start_btn = round_btn(parent, "Start", 28, 210, 170, 62, C_ACC, start_stop_cb);
    s_start_lbl = lv_obj_get_child(s_start_btn, 0);
    round_btn(parent, "Lap", 214, 210, 100, 62, 0x2A2D33, lap_reset_cb);
    round_btn(parent, "Reset", 322, 210, 60, 62, 0x2A2D33, reset_cb);

    s_lap_list = lv_obj_create(parent);
    lv_obj_remove_style_all(s_lap_list);
    lv_obj_set_size(s_lap_list, 354, 160);
    lv_obj_set_pos(s_lap_list, 28, 300);

    s_tick = lv_timer_create(tick_cb, 50, NULL);
}
