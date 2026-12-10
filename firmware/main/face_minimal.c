#include <math.h>
#include <stdio.h>
#include <string.h>
#include "settings.h"
#include "watch_face.h"

#ifndef M_PI
#define M_PI 3.14159265358979
#endif

/* Container coordinates, all positive. LVGL derives an lv_line's bounding box from
 * its point extents; negative coordinates collapse it to zero size, which is why
 * only part of the dial used to draw. */
#define CX 205
#define CY 232
#define C_FG    0xFFFFFF
#define C_DIM   0x555555
#define C_ACC   0x00D0FF
#define C_HAND  0xF0F0F0

static lv_obj_t *root;
static lv_obj_t *hand_h, *hand_m, *hand_s, *date_lbl;
static lv_point_precise_t ph[2], pm[2], ps[2];
/* lv_line_set_points keeps the caller's pointer — these must outlive create() */
static lv_point_precise_t tick_pts[12][2];
static char last_date[32];

/* File scope, not function statics: they must be reset every time the face is
 * mounted. Left over from the previous mount they compare equal to the current time,
 * every hand keeps the 12:00 seed from create(), and the face opens with both hands
 * pointing straight up. */
static int last_sec, last_min, last_hour;
static int last_secs_vis = -1;

static void line_at(lv_obj_t *parent, lv_obj_t **out, lv_point_precise_t *pts,
                    int w, uint32_t color)
{
    lv_obj_t *l = lv_line_create(parent);
    lv_line_set_points(l, pts, 2);
    lv_obj_set_style_line_width(l, w, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    if (out) {
        *out = l;
    }
}

static void aim(lv_point_precise_t *p, float deg, float len)
{
    float a = deg * (float)M_PI / 180.0f;
    p[0].x = CX;
    p[0].y = CY;
    p[1].x = (int32_t)(CX + sinf(a) * len);
    p[1].y = (int32_t)(CY - cosf(a) * len);
}

static void create(lv_obj_t *parent)
{
    root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    /* events must reach the swipe handler on the face container above us */
    lv_obj_add_flag(root, LV_OBJ_FLAG_EVENT_BUBBLE);

    for (int i = 0; i < 12; i++) {
        float a = (float)i * 30.0f * (float)M_PI / 180.0f;
        float sa = sinf(a), ca = cosf(a);
        float ro = (i % 3 == 0) ? 176.0f : 186.0f;
        float ri = 158.0f;
        tick_pts[i][0].x = (int32_t)(CX + sa * ro);
        tick_pts[i][0].y = (int32_t)(CY - ca * ro);
        tick_pts[i][1].x = (int32_t)(CX + sa * ri);
        tick_pts[i][1].y = (int32_t)(CY - ca * ri);

        lv_obj_t *l = lv_line_create(root);
        lv_line_set_points(l, tick_pts[i], 2);
        lv_obj_set_style_line_width(l, (i % 3 == 0) ? 6 : 3, 0);
        lv_obj_set_style_line_color(l, lv_color_hex((i % 3 == 0) ? 0xE0E0E0 : C_DIM), 0);
        lv_obj_set_style_line_rounded(l, true, 0);
    }

    line_at(root, &hand_h, ph, 12, C_HAND);
    line_at(root, &hand_m, pm, 8, C_HAND);
    line_at(root, &hand_s, ps, 3, C_ACC);
    if (!g_settings.show_seconds) {
        lv_obj_add_flag(hand_s, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *dot = lv_obj_create(root);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 18, 18);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(C_ACC), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_pos(dot, CX - 9, CY - 9);

    date_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(date_lbl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(date_lbl, lv_color_hex(0x9AA0A6), 0);
    lv_label_set_text(date_lbl, "");
    lv_obj_align(date_lbl, LV_ALIGN_BOTTOM_MID, 0, -62);

    memset(last_date, 0, sizeof(last_date));
    /* force the next update() to draw every hand from the real time */
    last_sec = last_min = last_hour = -1;
    last_secs_vis = -1;
}

static void update(const struct tm *now, int batt, bool charging)
{
    (void)batt;
    (void)charging;

    /* the seconds toggle can change while the face is mounted */
    int vis = g_settings.show_seconds ? 1 : 0;
    if (vis != last_secs_vis) {
        if (vis) {
            lv_obj_remove_flag(hand_s, LV_OBJ_FLAG_HIDDEN);
            last_sec = -1;   /* redraw it where it belongs, not where it was left */
        } else {
            lv_obj_add_flag(hand_s, LV_OBJ_FLAG_HIDDEN);
        }
        last_secs_vis = vis;
    }

    if (vis && now->tm_sec != last_sec) {
        aim(ps, (float)now->tm_sec * 6.0f, 168.0f);
        lv_line_set_points(hand_s, ps, 2);
        last_sec = now->tm_sec;
    }
    if (now->tm_min != last_min) {
        aim(pm, (float)now->tm_min * 6.0f + (float)now->tm_sec * 0.1f, 140.0f);
        lv_line_set_points(hand_m, pm, 2);
        last_min = now->tm_min;
    }
    if (now->tm_hour != last_hour) {
        aim(ph, (float)(now->tm_hour % 12) * 30.0f + (float)now->tm_min * 0.5f, 96.0f);
        lv_line_set_points(hand_h, ph, 2);
        last_hour = now->tm_hour;
    }

    static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *mo[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char buf[32];
    snprintf(buf, sizeof(buf), "%s, %s %d", wd[now->tm_wday % 7],
             mo[(now->tm_mon >= 0 && now->tm_mon < 12) ? now->tm_mon : 0], now->tm_mday);
    if (strcmp(buf, last_date)) {
        lv_label_set_text(date_lbl, buf);
        strcpy(last_date, buf);
    }
}

static void destroy(void)
{
    root = NULL;
    /* hands are gone with the container; the next mount must redraw them */
    last_sec = last_min = last_hour = -1;
    last_secs_vis = -1;
}

const watch_face_t face_minimal = {
    .name = "Analog",
    .create = create,
    .update = update,
    .destroy = destroy,
};
