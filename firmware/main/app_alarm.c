/* Alarm settings page: one daily alarm, hours and minutes, on/off.
 * The ringing itself lives in svc_alarm so it keeps working with no page open. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "apps.h"
#include "settings.h"
#include "svc_alarm.h"
#include "svc_time.h"
#include "ui.h"
#include "watch_drivers.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414
#define C_ON   0x6BE585

static lv_obj_t *s_time_lbl, *s_status, *s_toggle, *s_toggle_lbl;

static int mins_until(int hh, int mm)
{
    struct tm now;
    if (!svc_time_now(&now)) {
        return -1;
    }
    int d = (hh * 60 + mm) - (now.tm_hour * 60 + now.tm_min);
    if (d < 0) {
        d += 1440;
    }
    return d;
}

static void refresh(void)
{
    if (!s_time_lbl) {
        return;
    }
    if (g_settings.use_24h) {
        lv_label_set_text_fmt(s_time_lbl, "%02u:%02u", g_settings.alarm_hh, g_settings.alarm_mm);
    } else {
        int h = g_settings.alarm_hh % 12;
        if (h == 0) {
            h = 12;
        }
        lv_label_set_text_fmt(s_time_lbl, "%d:%02u", h, g_settings.alarm_mm);
    }
    lv_obj_set_style_text_color(s_time_lbl,
        lv_color_hex(g_settings.alarm_on ? C_FG : C_DIM), 0);

    if (s_toggle_lbl) {
        lv_label_set_text(s_toggle_lbl, g_settings.alarm_on ? "On" : "Off");
        lv_obj_set_style_text_color(s_toggle_lbl,
            lv_color_hex(g_settings.alarm_on ? 0x000000 : C_FG), 0);
    }
    if (s_toggle) {
        lv_obj_set_style_bg_color(s_toggle,
            lv_color_hex(g_settings.alarm_on ? C_ON : C_TILE), 0);
    }

    if (svc_alarm_ringing()) {
        lv_label_set_text(s_status, "ringing now");
    } else if (!g_settings.alarm_on) {
        lv_label_set_text(s_status, "off");
    } else {
        int d = mins_until(g_settings.alarm_hh, g_settings.alarm_mm);
        if (d < 0) {
            lv_label_set_text(s_status, "time not set");
        } else if (d < 60) {
            lv_label_set_text_fmt(s_status, "rings in %d min", d);
        } else {
            lv_label_set_text_fmt(s_status, "rings in %d h %d min", d / 60, d % 60);
        }
    }
}

static void adjust_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    int total = (int)g_settings.alarm_hh * 60 + g_settings.alarm_mm + d;
    while (total < 0) {
        total += 1440;
    }
    total %= 1440;
    g_settings.alarm_hh = (uint8_t)(total / 60);
    g_settings.alarm_mm = (uint8_t)(total % 60);
    settings_save();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    refresh();
}

static void toggle_cb(lv_event_t *e)
{
    (void)e;
    g_settings.alarm_on = !g_settings.alarm_on;
    settings_save();
    if (g_settings.vibe_on) {
        wd_motor_play(g_settings.alarm_on ? WD_HAPTIC_DOUBLE : WD_HAPTIC_TAP);
    }
    refresh();
}

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_back();
}

static void on_delete(lv_event_t *e)
{
    (void)e;
    s_time_lbl = s_status = s_toggle = s_toggle_lbl = NULL;
}

static lv_obj_t *chip(lv_obj_t *p, const char *text, int x, int y, int w, int h,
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
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_FG), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

void app_alarm_create(lv_obj_t *parent)
{
    lv_obj_add_event_cb(parent, on_delete, LV_EVENT_DELETE, NULL);

    chip(parent, LV_SYMBOL_LEFT, 22, 26, 64, 64, C_TILE, back_cb, NULL);

    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "ALARM");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);

    s_time_lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(s_time_lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time_lbl, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_time_lbl, "6:00");
    lv_obj_align(s_time_lbl, LV_ALIGN_TOP_MID, 0, 100);

    s_status = lv_label_create(parent);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_status, "");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 168);

    /* hour and minute nudgers: 1 h jumps, then 5 min jumps */
    chip(parent, "-1h", 28, 224, 84, 56, C_TILE, adjust_cb, (void *)(intptr_t)-60);
    chip(parent, "+1h", 118, 224, 84, 56, C_TILE, adjust_cb, (void *)(intptr_t)60);
    chip(parent, "-5m", 208, 224, 78, 56, C_TILE, adjust_cb, (void *)(intptr_t)-5);
    chip(parent, "+5m", 292, 224, 90, 56, C_TILE, adjust_cb, (void *)(intptr_t)5);

    s_toggle = chip(parent, "", 28, 300, 354, 60, C_TILE, toggle_cb, NULL);
    s_toggle_lbl = lv_label_create(s_toggle);
    lv_obj_set_style_text_font(s_toggle_lbl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_toggle_lbl, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_toggle_lbl, "Off");
    lv_obj_center(s_toggle_lbl);

    lv_obj_t *hint = lv_label_create(parent);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x3A3F46), 0);
    lv_label_set_text(hint, "buzzes daily, tap the screen to stop");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -18);

    refresh();
}
