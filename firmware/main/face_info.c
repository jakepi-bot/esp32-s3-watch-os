#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "settings.h"
#include "watch_face.h"
#include "watch_drivers.h"
#include "svc_steps.h"

static lv_obj_t *root, *rows[8];
static int64_t t0;

static lv_obj_t *row(lv_obj_t *parent, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0x9AA0A6), 0);
    lv_label_set_text(l, "");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 36, y);
    return l;
}

static void create(lv_obj_t *parent)
{
    root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    /* events must reach the swipe handler on the face container above us */
    lv_obj_add_flag(root, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t *h = lv_label_create(root);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(h, lv_color_hex(0x00D0FF), 0);
    lv_label_set_text(h, "SYSTEM");
    lv_obj_align(h, LV_ALIGN_TOP_LEFT, 36, 64);

    for (int i = 0; i < 8; i++) {
        rows[i] = row(root, 110 + i * 40);
    }
    t0 = esp_timer_get_time();
}

static void update(const struct tm *now, int batt, bool charging)
{
    (void)now;
    int mv = wd_pmu_battery_mv();
    int temp = wd_pmu_temp_c10();
    int64_t up = (esp_timer_get_time() - t0) / 1000000;

    lv_label_set_text_fmt(rows[0], "battery   %d%%%s", batt,
                          charging ? " (charging)" : "");
    lv_label_set_text_fmt(rows[1], "voltage   %d.%03d V", mv / 1000, mv % 1000);
    lv_label_set_text_fmt(rows[2], "pmu temp  %d.%d C", temp / 10, abs(temp % 10));
    lv_label_set_text_fmt(rows[3], "vbus      %s", wd_pmu_vbus_in() ? "in" : "out");
    lv_label_set_text_fmt(rows[4], "uptime    %" PRId64 "s", up);
    lv_label_set_text_fmt(rows[5], "heap      %u KB",
                          (unsigned)(esp_get_free_heap_size() / 1024));
    lv_label_set_text_fmt(rows[6], "psram     %u KB",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    /* the count belongs where a glance finds it; the tz offset is a setting, not a reading */
    lv_label_set_text_fmt(rows[7], "steps     %u", (unsigned)svc_steps_today());
}

static void destroy(void) { root = NULL; }

const watch_face_t face_info = {
    .name = "System",
    .create = create,
    .update = update,
    .destroy = destroy,
};
