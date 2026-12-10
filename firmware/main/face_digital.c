#include <stdio.h>
#include <string.h>
#include "settings.h"
#include "watch_face.h"
#include "svc_steps.h"

LV_FONT_DECLARE(lv_font_time_120);

#define C_FG   0xFFFFFF
#define C_DIM  0x9AA0A6
#define C_ACC  0x00D0FF
#define C_WARN 0xFFB020

static lv_obj_t *root, *time_lbl, *ampm_lbl, *secs_lbl, *date_lbl, *batt_lbl, *steps_lbl;
static uint32_t last_steps;
static char last_time[16], last_date[32], last_secs[8];
static int last_batt = -2;
static bool last_chg, last_12h;

static void create(lv_obj_t *parent)
{
    root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    /* events must reach the swipe handler on the face container above us */
    lv_obj_add_flag(root, LV_OBJ_FLAG_EVENT_BUBBLE);

    time_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(time_lbl, &lv_font_time_120, 0);
    lv_obj_set_style_text_color(time_lbl, lv_color_hex(C_FG), 0);
    lv_label_set_text(time_lbl, "--:--");
    lv_obj_align(time_lbl, LV_ALIGN_CENTER, 0, -46);

    /* AM/PM sits at the baseline of the big digits. Note: the 120px font only carries
     * 0123456789: — no space glyph — so the time string must never be space-padded. */
    ampm_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(ampm_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(ampm_lbl, lv_color_hex(C_ACC), 0);
    lv_label_set_text(ampm_lbl, "");

    secs_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(secs_lbl, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(secs_lbl, lv_color_hex(C_ACC), 0);
    lv_label_set_text(secs_lbl, "");

    /* Steps sit under the date: the one number a watch wearer glances at besides
     * the time, and there is a clear band for it above the notifications dot. */
    steps_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(steps_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(steps_lbl, lv_color_hex(C_DIM), 0);
    lv_label_set_text(steps_lbl, "");
    lv_obj_align(steps_lbl, LV_ALIGN_CENTER, 0, 148);

    date_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(date_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(date_lbl, lv_color_hex(C_DIM), 0);
    lv_label_set_text(date_lbl, "");
    lv_obj_align(date_lbl, LV_ALIGN_CENTER, 0, 108);

    batt_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(batt_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(batt_lbl, lv_color_hex(C_DIM), 0);
    lv_obj_align(batt_lbl, LV_ALIGN_TOP_RIGHT, -40, 84);
    lv_label_set_text(batt_lbl, "");

    last_steps = 0xFFFFFFFFu;
    if (steps_lbl) {
        lv_label_set_text_fmt(steps_lbl, "%u steps", (unsigned)svc_steps_today());
        last_steps = svc_steps_today();
    }
    memset(last_time, 0, sizeof(last_time));
    memset(last_date, 0, sizeof(last_date));
    memset(last_secs, 0, sizeof(last_secs));
    last_batt = -2;
    last_12h = g_settings.use_24h;
}

static void update(const struct tm *now, int batt, bool charging)
{
    char buf[16];
    const bool h24 = g_settings.use_24h;

    if (h24) {
        snprintf(buf, sizeof(buf), "%02d:%02d", now->tm_hour, now->tm_min);
    } else {
        int h = now->tm_hour % 12;
        if (h == 0) {
            h = 12;
        }
        snprintf(buf, sizeof(buf), "%d:%02d", h, now->tm_min);
    }

    if (strcmp(buf, last_time) || h24 != last_12h) {
        lv_label_set_text(time_lbl, buf);
        strcpy(last_time, buf);
        last_12h = h24;

        if (h24) {
            lv_label_set_text(ampm_lbl, "");
            lv_obj_add_flag(ampm_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text(ampm_lbl, now->tm_hour < 12 ? "AM" : "PM");
            lv_obj_remove_flag(ampm_lbl, LV_OBJ_FLAG_HIDDEN);
            /* superscript right of the time, level with the top of the digits */
            lv_obj_align_to(ampm_lbl, time_lbl, LV_ALIGN_OUT_RIGHT_TOP, 10, 26);
        }

        /* seconds live top-left, mirroring the battery in the top-right: no collision
         * with the AM/PM superscript however wide the time string gets */
        lv_obj_align(secs_lbl, LV_ALIGN_TOP_LEFT, 40, 84);
    }

    if (g_settings.show_seconds) {
        snprintf(buf, sizeof(buf), "%02d", now->tm_sec);
        if (strcmp(buf, last_secs)) {
            lv_label_set_text(secs_lbl, buf);
            strcpy(last_secs, buf);
        }
        lv_obj_remove_flag(secs_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(secs_lbl, LV_OBJ_FLAG_HIDDEN);
        last_secs[0] = '\0';
    }

    static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *mo[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int w = now->tm_wday % 7;
    int m = (now->tm_mon >= 0 && now->tm_mon < 12) ? now->tm_mon : 0;
    snprintf(buf, sizeof(buf), "%s, %s %d", wd[w], mo[m], now->tm_mday);
    if (strcmp(buf, last_date)) {
        lv_label_set_text(date_lbl, buf);
        strcpy(last_date, buf);
    }

    uint32_t steps = svc_steps_today();
    if (steps != last_steps) {
        lv_label_set_text_fmt(steps_lbl, "%u steps", (unsigned)steps);
        last_steps = steps;
    }

    if (batt != last_batt || charging != last_chg) {
        if (batt < 0) {
            lv_label_set_text(batt_lbl, charging ? LV_SYMBOL_CHARGE : "");
        } else if (charging) {
            lv_label_set_text_fmt(batt_lbl, LV_SYMBOL_CHARGE " %d%%", batt);
        } else {
            lv_label_set_text_fmt(batt_lbl, "%d%%", batt);
        }
        lv_obj_set_style_text_color(batt_lbl,
            lv_color_hex(batt >= 0 && batt <= 20 ? C_WARN : C_DIM), 0);
        last_batt = batt;
        last_chg = charging;
    }
}

static void destroy(void) { root = NULL; }

const watch_face_t face_digital = {
    .name = "Digital",
    .create = create,
    .update = update,
    .destroy = destroy,
};
