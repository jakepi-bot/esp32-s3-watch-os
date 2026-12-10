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
#define C_WARN 0xFFB020

static lv_obj_t *s_time, *s_status;
static lv_timer_t *s_tick;
static lv_obj_t *s_page;
static int s_set_s = 300;        /* configured duration */
static int64_t s_deadline_us;    /* absolute, 0 = not running */
static int64_t s_remaining_us;   /* when paused */
static bool s_running;
static bool s_fired;
static bool s_started;

static int remaining_s(void)
{
    int64_t r;
    if (s_running) {
        r = s_deadline_us - esp_timer_get_time();
        if (r < 0) {
            r = 0;
        }
    } else {
        r = s_remaining_us;
    }
    return (int)((r + 999999) / 1000000);
}

static void show(void)
{
    int r = remaining_s();
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d:%02d", r / 60, r % 60);
    lv_label_set_text(s_time, buf);
    if (s_fired) {
        lv_obj_set_style_text_color(s_time, lv_color_hex(C_WARN), 0);
        lv_label_set_text(s_status, "time's up");
    } else if (s_running) {
        lv_obj_set_style_text_color(s_time, lv_color_hex(C_FG), 0);
        lv_label_set_text(s_status, "running");
    } else if (s_started && s_remaining_us > 0) {
        lv_obj_set_style_text_color(s_time, lv_color_hex(C_DIM), 0);
        lv_label_set_text(s_status, "paused");
    } else {
        lv_obj_set_style_text_color(s_time, lv_color_hex(C_FG), 0);
        lv_label_set_text(s_status, "ready");
    }
}

static void tick_cb(lv_timer_t *t)
{
    if (!s_time || !lv_obj_is_valid(s_time)) {
        lv_timer_delete(t);
        s_tick = NULL;
        return;
    }
    if (s_running && esp_timer_get_time() >= s_deadline_us) {
        s_running = false;
        s_remaining_us = 0;
        s_fired = true;
        if (g_settings.vibe_on) {
            /* One buzz was easy to miss under a sleeve; three is an alarm. */
            wd_motor_play(WD_HAPTIC_ALARM);
        }
    }
    show();
}

/* Bench hook: "tim <sec>" arms and starts a timer without a finger, so the expiry
 * path (and its buzz) can be checked over the console. */
void app_timer_test(int secs)
{
    if (secs < 1) {
        secs = 1;
    }
    s_set_s = secs;
    s_remaining_us = (int64_t)secs * 1000000;
    s_deadline_us = esp_timer_get_time() + s_remaining_us;
    s_running = true;
    s_started = true;
    s_fired = false;
    show();
}

static void start_cb(lv_event_t *e)
{
    (void)e;
    if (s_fired) {
        s_fired = false;
        s_remaining_us = (int64_t)s_set_s * 1000000;
    }
    if (s_remaining_us <= 0) {
        s_remaining_us = (int64_t)s_set_s * 1000000;
    }
    s_deadline_us = esp_timer_get_time() + s_remaining_us;
    s_running = true;
    s_started = true;
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    show();
}

static void pause_cb(lv_event_t *e)
{
    (void)e;
    if (!s_running) {
        return;
    }
    int64_t left = s_deadline_us - esp_timer_get_time();
    s_remaining_us = left > 0 ? left : 0;
    s_running = false;
    s_started = true;
    show();
}

static void reset_cb(lv_event_t *e)
{
    (void)e;
    s_running = false;
    s_started = false;
    s_fired = false;
    s_remaining_us = (int64_t)s_set_s * 1000000;
    show();
}

static void preset_cb(lv_event_t *e)
{
    int secs = (int)(intptr_t)lv_event_get_user_data(e);
    s_set_s = secs;
    s_running = false;
    s_fired = false;
    s_remaining_us = (int64_t)secs * 1000000;
    show();
}

static void adjust_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    s_set_s += d;
    if (s_set_s < 10) {
        s_set_s = 10;
    }
    if (s_set_s > 99 * 60) {
        s_set_s = 99 * 60;
    }
    if (!s_running) {
        s_fired = false;
        s_remaining_us = (int64_t)s_set_s * 1000000;
    }
    show();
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

static void alarm_cb(lv_event_t *e)
{
    (void)e;
    ui_open_app(app_alarm_create);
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
    s_time = s_status = NULL;
}

static lv_obj_t *btn(lv_obj_t *p, const char *text, int x, int y, int w, int h,
                     uint32_t bg, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    }
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(bg == C_ACC ? 0x000000 : C_FG), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

void app_timer_create(lv_obj_t *parent)
{
    s_running = false;
    s_fired = false;
    s_remaining_us = (int64_t)s_set_s * 1000000;
    cleanup_guard(parent, on_delete);
    s_page = parent;

    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "TIMER");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);

    /* the alarm lives one tap away from the timer, which is where it is looked for */
    btn(parent, "Alarm", 300, 26, 86, 44, C_TILE, alarm_cb, NULL);

    s_time = lv_label_create(parent);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_time, "05:00");
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 92);

    s_status = lv_label_create(parent);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_status, "ready");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 156);

    /* presets */
    btn(parent, "1m", 28, 192, 78, 48, C_TILE, preset_cb, (void *)(intptr_t)60);
    btn(parent, "3m", 118, 192, 78, 48, C_TILE, preset_cb, (void *)(intptr_t)180);
    btn(parent, "5m", 208, 192, 78, 48, C_TILE, preset_cb, (void *)(intptr_t)300);
    btn(parent, "10m", 298, 192, 84, 48, C_TILE, preset_cb, (void *)(intptr_t)600);

    btn(parent, "-30s", 28, 254, 100, 52, C_TILE, adjust_cb, (void *)(intptr_t)-30);
    btn(parent, "+30s", 282, 254, 100, 52, C_TILE, adjust_cb, (void *)(intptr_t)30);

    btn(parent, "Start", 28, 320, 170, 62, C_ACC, start_cb, NULL);
    btn(parent, "Pause", 214, 320, 100, 62, C_TILE, pause_cb, NULL);
    btn(parent, "Reset", 322, 320, 60, 62, C_TILE, reset_cb, NULL);

    s_tick = lv_timer_create(tick_cb, 200, NULL);
    show();
}
