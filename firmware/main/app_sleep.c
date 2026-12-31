#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "apps.h"
#include "svc_night.h"
#include "svc_sleep.h"
#include "ui.h"

#define C_BG   0x000000
#define C_FG   0xF2F5FF
#define C_DIM  0x8A93A6
#define C_ACC  0x9BB4FF
#define C_TILE 0x1A1D24

static lv_obj_t *s_page;
static lv_obj_t *s_big, *s_sub, *s_span, *s_foot, *s_chart, *s_empty, *s_hint;

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_back();
}

static void sleep_now_cb(lv_event_t *e)
{
    (void)e;
    svc_night_enter();
}

static void on_delete(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    s_big = s_sub = s_span = s_foot = s_chart = s_empty = s_hint = NULL;
}

static void hhmm(uint16_t min, char *out, size_t len)
{
    snprintf(out, len, "%02u:%02u", (unsigned)(min / 60) % 24, (unsigned)(min % 60));
}

static void hm(uint16_t min, char *out, size_t len)
{
    if (min >= 60) {
        snprintf(out, len, "%uh %02um", (unsigned)(min / 60), (unsigned)(min % 60));
    } else {
        snprintf(out, len, "%um", (unsigned)min);
    }
}

/* One bar per five minutes: tall and bright while asleep, a short dim stub for a
 * wake. The shape is the point - a night that reads as one solid block is either
 * excellent sleep or a sensor that never moved, and the numbers tell you which. */
static void build_chart(const sleep_night_t *n)
{
    lv_obj_clean(s_chart);
    static uint8_t seg[SLEEP_SEGS];
    int cnt = svc_sleep_segments(seg, SLEEP_SEGS);
    if (cnt <= 0) {
        return;
    }
    const int w = 378, base = 78, peak = 62;
    for (int i = 0; i < cnt; i++) {
        int x = (i * w) / cnt;
        int nxt = ((i + 1) * w) / cnt;
        int bw = nxt - x - 1;
        if (bw < 1) {
            bw = 1;
        }
        int h = seg[i] == 1 ? peak : 10;
        lv_obj_t *bar = lv_obj_create(s_chart);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, bw, h);
        lv_obj_set_pos(bar, x, base - h);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(seg[i] == 1 ? C_ACC : 0x3A3F46), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    }
    (void)n;
}

void app_sleep_create(lv_obj_t *parent)
{
    lv_obj_add_event_cb(parent, on_delete, LV_EVENT_DELETE, NULL);
    s_page = parent;

    lv_obj_t *back = lv_obj_create(parent);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, 64, 64);
    lv_obj_set_pos(back, 22, 26);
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
    lv_label_set_text(t, "SLEEP");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);

    /* the same action as the quick setting, so the app can put you to bed */
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, 100, 48);
    lv_obj_set_pos(chip, 288, 34);   /* inside R104 at this height */
    lv_obj_set_style_radius(chip, 24, 0);
    lv_obj_set_style_bg_color(chip, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(chip, sleep_now_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(chip);
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cl, lv_color_hex(C_ACC), 0);
    lv_label_set_text(cl, "Sleep now");
    lv_obj_center(cl);

    s_empty = lv_label_create(parent);
    lv_obj_set_style_text_font(s_empty, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_empty, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_empty, "No sleep yet");
    lv_obj_align(s_empty, LV_ALIGN_TOP_MID, 0, 140);

    s_hint = lv_label_create(parent);
    lv_obj_set_style_text_font(s_hint, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(0x3A3F46), 0);
    lv_label_set_text(s_hint, "wear it overnight");
    lv_obj_align_to(s_hint, s_empty, LV_ALIGN_OUT_BOTTOM_MID, 0, 10);

    s_big = lv_label_create(parent);
    lv_obj_set_style_text_font(s_big, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_big, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_big, "");
    lv_obj_align(s_big, LV_ALIGN_TOP_MID, 0, 130);

    s_sub = lv_label_create(parent);
    lv_obj_set_style_text_font(s_sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_sub, "");
    lv_obj_align(s_sub, LV_ALIGN_TOP_MID, 0, 196);

    s_chart = lv_obj_create(parent);
    lv_obj_remove_style_all(s_chart);
    lv_obj_set_size(s_chart, 378, 80);
    lv_obj_set_pos(s_chart, 16, 234);
    lv_obj_remove_flag(s_chart, LV_OBJ_FLAG_SCROLLABLE);

    s_span = lv_label_create(parent);
    lv_obj_set_style_text_font(s_span, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_span, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_span, "");
    lv_obj_align(s_span, LV_ALIGN_TOP_MID, 0, 330);

    s_foot = lv_label_create(parent);
    lv_obj_set_style_text_font(s_foot, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_foot, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_foot, "");
    lv_obj_align(s_foot, LV_ALIGN_TOP_MID, 0, 364);

    sleep_night_t n;
    if (svc_sleep_last(&n)) {
        char buf[40], a[12], b[12];
        hm(n.asleep_m, a, sizeof(a));
        lv_label_set_text(s_big, a);
        snprintf(buf, sizeof(buf), "%u%% efficient", (unsigned)n.eff_pct);
        lv_label_set_text(s_sub, buf);
        hhmm(n.bed_m, a, sizeof(a));
        hhmm(n.wake_m, b, sizeof(b));
        snprintf(buf, sizeof(buf), "%s - %s", a, b);
        lv_label_set_text(s_span, buf);
        snprintf(buf, sizeof(buf), "%u wakes, %u min awake", (unsigned)n.awakenings,
                 (unsigned)n.waso_m);
        lv_label_set_text(s_foot, buf);
        lv_obj_add_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
        if (s_hint) {
            lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
        }
        build_chart(&n);
    } else {
        lv_obj_add_flag(s_big, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_sub, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_span, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_foot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_chart, LV_OBJ_FLAG_HIDDEN);
    }
}
