#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "apps.h"
#include "settings.h"
#include "svc_night.h"
#include "svc_notif.h"
#include "svc_time.h"
#include "ui.h"
#include "watch_drivers.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414
#define C_BG   0x000000

static const char *TAG = "alerts";

static lv_obj_t *s_page;
static lv_obj_t *s_list;
static lv_obj_t *s_count_lbl;
static lv_obj_t *s_empty;
static lv_obj_t *s_detail;      /* full-text view for one alert */
static uint32_t  s_gest_guard;  /* a swipe also reports a click; ignore the click */

/* LVGL's LV_EVENT_GESTURE needs a long, fast drag, and inside a scrollable list it
 * often never arrives at all - which is why every dismiss swipe landed as a tap and
 * opened the card. Measure the drag ourselves: press point to release point. 55 px
 * sideways, and clearly more sideways than down, is a swipe whatever its speed. */
#define SWIPE_MIN_PX 55
static lv_point_t s_press;
static bool       s_press_valid;

static void swipe_press_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *in = lv_indev_active();
    if (in) {
        lv_indev_get_point(in, &s_press);
        s_press_valid = true;
    }
}

static bool swipe_horizontal(int *dx_out)
{
    lv_indev_t *in = lv_indev_active();
    if (!s_press_valid || !in) {
        return false;
    }
    lv_point_t p;
    lv_indev_get_point(in, &p);
    int dx = (int)p.x - (int)s_press.x;
    int dy = (int)p.y - (int)s_press.y;
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    if (adx < SWIPE_MIN_PX || adx <= ady) {
        return false;
    }
    if (dx_out) {
        *dx_out = dx;
    }
    return true;
}

void app_notif_rebuild(void);

static const char *cat_name(uint8_t c)
{
    switch (c) {
    case NC_INCOMING_CALL: return "Incoming call";
    case NC_MISSED_CALL:   return "Missed call";
    case NC_VOICEMAIL:     return "Voicemail";
    case NC_SOCIAL:        return "Social";
    case NC_SCHEDULE:      return "Calendar";
    case NC_EMAIL:         return "Mail";
    case NC_NEWS:          return "News";
    case NC_HEALTH:        return "Health";
    case NC_BUSINESS:      return "Finance";
    case NC_LOCATION:      return "Location";
    case NC_ENTERTAINMENT: return "Media";
    default:               return "Alert";
    }
}

static void detail_close(void)
{
    if (s_detail) {
        lv_obj_delete(s_detail);
        s_detail = NULL;
    }
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    /* the release that ends a swipe also reports a click */
    if (lv_tick_elaps(s_gest_guard) < 400) {
        return;
    }
    detail_close();
}

static void detail_dismiss_cb(lv_event_t *e)
{
    (void)e;
    detail_close();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    app_notif_rebuild();
}

static void detail_gesture_cb(lv_event_t *e)
{
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
    if (d != LV_DIR_LEFT && d != LV_DIR_RIGHT) {
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_gest_guard = lv_tick_get();
    ESP_LOGI(TAG, "swipe dismiss row %d", idx);
    wd_notif_remove(idx);
    ui_notif_dot_refresh();
    detail_dismiss_cb(e);
}

/* Swipes dismiss on the next LVGL pass: deleting the pressed object inside its own
 * RELEASED handler is not safe, and the CLICKED that follows is swallowed by the
 * guard in the meantime. */
static void dismiss_row_async(void *arg)
{
    int idx = (int)(intptr_t)arg;
    if (!wd_notif_get(idx)) {
        return;
    }
    wd_notif_remove(idx);
    ui_notif_dot_refresh();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    app_notif_rebuild();
}

static void dismiss_detail_async(void *arg)
{
    int idx = (int)(intptr_t)arg;
    if (wd_notif_get(idx)) {
        wd_notif_remove(idx);
        ui_notif_dot_refresh();
    }
    detail_close();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    app_notif_rebuild();
}

static void row_release_cb(lv_event_t *e)
{
    int dx = 0;
    bool swipe = swipe_horizontal(&dx);
    s_press_valid = false;
    if (!swipe) {
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_gest_guard = lv_tick_get();
    ESP_LOGI(TAG, "swipe dismiss row %d (dx=%d)", idx, dx);
    lv_async_call(dismiss_row_async, (void *)(intptr_t)idx);
}

static void detail_release_cb(lv_event_t *e)
{
    int dx = 0;
    bool swipe = swipe_horizontal(&dx);
    s_press_valid = false;
    if (!swipe) {
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_gest_guard = lv_tick_get();
    ESP_LOGI(TAG, "swipe dismiss detail %d (dx=%d)", idx, dx);
    lv_async_call(dismiss_detail_async, (void *)(intptr_t)idx);
}

/* Full text for one alert: the list only has room for three clipped lines. */
static void detail_open(int idx)
{
    const wd_notif_t *n = wd_notif_get(idx);
    if (!n || s_detail) {
        return;
    }
    detail_close();

    lv_obj_t *d = lv_obj_create(s_page);
    lv_obj_remove_style_all(d);
    lv_obj_set_size(d, 378, 288);
    lv_obj_set_pos(d, 16, 176);
    lv_obj_set_style_radius(d, 20, 0);
    lv_obj_set_style_bg_color(d, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(d, 18, 0);
    /* Without a layout every label sits at the same origin and the title draws
     * straight through the body. Column flow gives each one its own height, which a
     * wrapped title changes on the fly. */
    lv_obj_set_flex_flow(d, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(d, 10, 0);
    lv_obj_set_scroll_dir(d, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(d, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_add_flag(d, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(d, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(d, detail_gesture_cb, LV_EVENT_GESTURE, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(d, swipe_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(d, detail_release_cb, LV_EVENT_RELEASED, (void *)(intptr_t)idx);
    s_detail = d;

    lv_obj_t *app = lv_label_create(d);
    lv_obj_set_style_text_font(app, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(app, lv_color_hex(C_ACC), 0);
    lv_label_set_text(app, n->app[0] ? n->app : cat_name(n->category));
    lv_obj_set_width(app, 330);
    lv_label_set_long_mode(app, LV_LABEL_LONG_WRAP);

    lv_obj_t *title = lv_label_create(d);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_FG), 0);
    lv_label_set_text(title, n->title[0] ? n->title : cat_name(n->category));
    lv_obj_set_width(title, 330);
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_pad_top(title, 10, 0);

    lv_obj_t *body = lv_label_create(d);
    lv_obj_set_style_text_font(body, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(body, lv_color_hex(C_FG), 0);
    lv_label_set_text(body, n->body[0] ? n->body : "(no message text)");
    lv_obj_set_width(body, 330);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_pad_top(body, 14, 0);

    char when[32];
    time_t now = time(NULL);
    long ago = (long)(now - n->when);
    if (ago >= 0 && ago < 60) {
        snprintf(when, sizeof(when), "just now");
    } else if (ago < 3600) {
        snprintf(when, sizeof(when), "%ld min ago", ago / 60);
    } else if (ago < 86400) {
        snprintf(when, sizeof(when), "%ld h ago", ago / 3600);
    } else {
        snprintf(when, sizeof(when), "%ld d ago", ago / 86400);
    }
    lv_obj_t *t = lv_label_create(d);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_DIM), 0);
    lv_label_set_text_fmt(t, "%s - tap to close, swipe to dismiss", when);
    lv_obj_set_width(t, 330);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_pad_top(t, 16, 0);
}

static void row_gesture_cb(lv_event_t *e)
{
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
    if (d != LV_DIR_LEFT && d != LV_DIR_RIGHT) {
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_gest_guard = lv_tick_get();
    ESP_LOGI(TAG, "swipe dismiss row %d", idx);
    wd_notif_remove(idx);
    ui_notif_dot_refresh();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    app_notif_rebuild();
}

static void row_click_cb(lv_event_t *e)
{
    /* the swipe that dismissed a card also reports a click on it */
    if (lv_tick_elaps(s_gest_guard) < 400) {
        return;
    }
    detail_open((int)(intptr_t)lv_event_get_user_data(e));
}

static void row_create(int idx, int y)
{
    const wd_notif_t *n = wd_notif_get(idx);
    if (!n) {
        return;
    }
    lv_obj_t *row = lv_obj_create(s_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 378, 118);
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_style_radius(row, 18, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, row_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(row, row_gesture_cb, LV_EVENT_GESTURE, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(row, swipe_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(row, row_release_cb, LV_EVENT_RELEASED, (void *)(intptr_t)idx);

    /* unread dot */
    if (!n->read) {
        lv_obj_t *dot = lv_obj_create(row);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_pos(dot, 16, 20);
        lv_obj_set_style_radius(dot, 5, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(C_ACC), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }

    lv_obj_t *app = lv_label_create(row);
    lv_obj_set_style_text_font(app, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(app, lv_color_hex(C_ACC), 0);
    lv_label_set_text(app, n->app[0] ? n->app : cat_name(n->category));
    lv_obj_set_pos(app, 34, 8);
    lv_obj_set_width(app, 320);
    lv_obj_set_height(app, 22);
    lv_label_set_long_mode(app, LV_LABEL_LONG_DOT);

    lv_obj_t *title = lv_label_create(row);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_FG), 0);
    lv_label_set_text(title, n->title[0] ? n->title : cat_name(n->category));
    lv_obj_set_pos(title, 34, 32);
    lv_obj_set_width(title, 330);
    /* A height is what makes LONG_DOT clip to one line. Without it the label grows
     * and the second line runs straight through the body text below. */
    lv_obj_set_height(title, 32);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);

    lv_obj_t *body = lv_label_create(row);
    lv_obj_set_style_text_font(body, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(body, lv_color_hex(C_DIM), 0);
    lv_label_set_text(body, n->body);
    lv_obj_set_pos(body, 34, 68);
    lv_obj_set_width(body, 330);
    lv_obj_set_height(body, 26);
    lv_label_set_long_mode(body, LV_LABEL_LONG_DOT);
}

void app_notif_rebuild(void)
{
    if (!s_list) {
        return;
    }
    detail_close();
    lv_obj_clean(s_list);

    int n = wd_notif_count();
    if (s_count_lbl) {
        if (n == 0) {
            lv_label_set_text(s_count_lbl, "");
        } else {
            lv_label_set_text_fmt(s_count_lbl, "%d", n);
        }
    }
    if (n == 0) {
        if (!s_empty) {
            s_empty = lv_obj_create(s_list);
            lv_obj_remove_style_all(s_empty);
            lv_obj_set_size(s_empty, 378, 300);

            lv_obj_t *i = lv_label_create(s_empty);
            lv_obj_set_style_text_font(i, &lv_font_montserrat_48, 0);
            lv_obj_set_style_text_color(i, lv_color_hex(0x3A3F46), 0);
            lv_label_set_text(i, LV_SYMBOL_BELL);
            lv_obj_align(i, LV_ALIGN_TOP_MID, 0, 40);

            lv_obj_t *l = lv_label_create(s_empty);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
            lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
            lv_label_set_text(l, "No notifications");
            lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 120);
        }
        return;
    }
    s_empty = NULL;

    int y = 0;
    for (int i = 0; i < n; i++) {
        row_create(i, y);
        y += 126;
    }
    lv_obj_set_height(s_list, y > 0 ? y : 1);
}

static void clear_all_cb(lv_event_t *e)
{
    (void)e;
    ESP_LOGI(TAG, "clear all");
    wd_notif_clear_all();
    ui_notif_dot_refresh();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_DOUBLE);
    }
    app_notif_rebuild();
}

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_back();
}

static void night_cb(lv_event_t *e)
{
    (void)e;
    svc_night_enter();
}

/* The vibration chip is a switch, so it has to look like one: the icon reads
 * muted and the whole chip goes grey when it is off, without opening anything. */
static lv_obj_t *s_vib_icon, *s_vib_lbl;

static void vib_style(void)
{
    bool on = g_settings.vibe_on;
    if (s_vib_icon) {
        lv_label_set_text(s_vib_icon, on ? LV_SYMBOL_BELL : LV_SYMBOL_MUTE);
        lv_obj_set_style_text_color(s_vib_icon, lv_color_hex(on ? 0x7FE3A0 : 0x4A4F57), 0);
    }
    if (s_vib_lbl) {
        lv_obj_set_style_text_color(s_vib_lbl, lv_color_hex(on ? C_FG : C_DIM), 0);
    }
}

static void vib_cb(lv_event_t *e)
{
    (void)e;
    g_settings.vibe_on = !g_settings.vibe_on;
    settings_save();
    vib_style();
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);    /* the answer to "is it on now?" */
    }
}

/* Quick settings live between the header and the list. Two chips, side by side
 * and thumb-sized: the whole point is hitting them without aiming. */
#define CHIP_H 84
static lv_obj_t *make_chip(lv_obj_t *row, int x, const char *icon, const char *text,
                           lv_event_cb_t cb)
{
    lv_obj_t *b = lv_obj_create(row);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 183, CHIP_H);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *i = lv_label_create(b);
    lv_obj_set_style_text_font(i, &lv_font_montserrat_24, 0);
    lv_label_set_text(i, icon);
    lv_obj_set_pos(i, 20, 28);

    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_label_set_text(l, text);
    lv_obj_set_pos(l, 58, 31);

    lv_obj_set_user_data(b, i);
    return b;
}

static void build_quick_settings(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 378, CHIP_H);
    /* Below the back button, not under it: the row used to start at y=80 while back
     * ends at y=90, and the row is built afterwards, so it drew over the bottom of the
     * button and took its taps. Nothing may overlap back's 64 px circle. */
    lv_obj_set_pos(row, 16, 100);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    /* Sleep on the right, vibrate on the left: the left chip sits directly beneath the
     * back button, and a mode that darkens the watch is the last thing a thumb reaching
     * for back should land on. */
    lv_obj_t *slp = make_chip(row, 195, LV_SYMBOL_EYE_CLOSE, "Sleep", night_cb);
    lv_obj_t *ic = lv_obj_get_user_data(slp);
    lv_obj_set_style_text_color(ic, lv_color_hex(0x9BB4FF), 0);
    /* The Vibrate chip gets its label colour from vib_style(); without one the Sleep
     * label falls back to the theme default and renders at background contrast, which
     * reads as a blank button. */
    lv_obj_set_style_text_color(lv_obj_get_child(slp, 1), lv_color_hex(C_FG), 0);

    lv_obj_t *vib = make_chip(row, 0, LV_SYMBOL_BELL, "Vibrate", vib_cb);
    s_vib_icon = lv_obj_get_user_data(vib);
    /* the label sits next to the icon; keep both so the state can be repainted */
    s_vib_lbl = lv_obj_get_child(vib, 1);
    vib_style();
}

static void notif_on_delete(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    s_list = s_count_lbl = s_empty = s_detail = NULL;
}

void app_notif_create(lv_obj_t *parent)
{
    lv_obj_add_event_cb(parent, notif_on_delete, LV_EVENT_DELETE, NULL);
    s_page = parent;
    s_detail = NULL;
    /* header */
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
    lv_label_set_text(t, "ALERTS");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);

    s_count_lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(s_count_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_count_lbl, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_count_lbl, "");
    lv_obj_align(s_count_lbl, LV_ALIGN_TOP_LEFT, 78, 44);

    if (wd_notif_count() > 0) {
        lv_obj_t *clr = lv_obj_create(parent);
        lv_obj_remove_style_all(clr);
        lv_obj_set_size(clr, 116, 44);
        lv_obj_set_pos(clr, 278, 28);
        lv_obj_set_style_radius(clr, 22, 0);
        lv_obj_set_style_bg_color(clr, lv_color_hex(C_TILE), 0);
        lv_obj_set_style_bg_opa(clr, LV_OPA_COVER, 0);
        lv_obj_add_flag(clr, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(clr, clear_all_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *cl = lv_label_create(clr);
        lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(cl, lv_color_hex(C_FG), 0);
        lv_label_set_text(cl, "Clear all");
        lv_obj_center(cl);
    }

    build_quick_settings(parent);

    s_list = lv_obj_create(parent);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 378, 272);
    lv_obj_set_pos(s_list, 16, 192);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    s_empty = NULL;
    app_notif_rebuild();

    wd_notif_mark_all_read();
    ui_notif_dot_refresh();

    lv_obj_t *hint = lv_label_create(parent);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x3A3F46), 0);
    lv_label_set_text(hint, wd_notif_count() ? "tap to open / swipe to dismiss" : "");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -10);
}
