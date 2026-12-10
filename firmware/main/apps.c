#include <stdio.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "apps.h"
#include "settings.h"
#include "svc_time.h"
#include "ui.h"
#include "watch_drivers.h"
#include "watch_face.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414


static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_back();
}

static void header(lv_obj_t *parent, const char *title)
{
    lv_obj_t *back = lv_obj_create(parent);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, 64, 64);
    lv_obj_set_pos(back, 8, 20);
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
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 38);
}

/* ---------------- power ---------------- */

void app_power_create(lv_obj_t *parent)
{
    header(parent, "POWER");
    int pct = wd_pmu_battery_pct();
    int mv = wd_pmu_battery_mv();
    int t = wd_pmu_temp_c10();

    lv_obj_t *big = lv_label_create(parent);
    lv_obj_set_style_text_font(big, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(big, lv_color_hex(C_FG), 0);
    if (pct < 0) {
        lv_label_set_text(big, "--%");
    } else {
        lv_label_set_text_fmt(big, "%d%%", pct);
    }
    lv_obj_align(big, LV_ALIGN_TOP_MID, 0, 92);

    lv_obj_t *st = lv_label_create(parent);
    lv_obj_set_style_text_font(st, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(st, lv_color_hex(wd_pmu_charging() ? 0x6BE585 : C_DIM), 0);
    lv_label_set_text(st, wd_pmu_charging() ? "charging"
                    : wd_pmu_vbus_in() ? "on USB" : "on battery");
    lv_obj_align(st, LV_ALIGN_TOP_MID, 0, 150);

    const char *labels[] = {"voltage", "charge state", "USB", "PMU temp", "battery"};
    char vals[5][32];
    snprintf(vals[0], 32, "%d.%03d V", mv / 1000, mv % 1000);
    snprintf(vals[1], 32, "%s", wd_pmu_charging() ? "charging" : "discharging");
    snprintf(vals[2], 32, "%s", wd_pmu_vbus_in() ? "present" : "absent");
    snprintf(vals[3], 32, "%d.%d C", t / 10, abs(t % 10));
    snprintf(vals[4], 32, "%s", wd_pmu_battery_present() ? "present" : "absent");

    for (int i = 0; i < 5; i++) {
        int y = 210 + i * 46;
        lv_obj_t *l = lv_label_create(parent);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
        lv_label_set_text(l, labels[i]);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, 36, y);

        lv_obj_t *v = lv_label_create(parent);
        lv_obj_set_style_text_font(v, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(v, lv_color_hex(C_FG), 0);
        lv_label_set_text(v, vals[i]);
        lv_obj_align(v, LV_ALIGN_TOP_RIGHT, -36, y);
    }
}

/* ---------------- about ---------------- */

void app_about_create(lv_obj_t *parent)
{
    header(parent, "ABOUT");

    const esp_app_desc_t *d = esp_app_get_description();
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    struct tm now;
    bool have = svc_time_now(&now);

    char lines[7][48];
    snprintf(lines[0], 48, "watch-os %s", d->version);
    snprintf(lines[1], 48, "built %s %s", d->date, d->time);
    snprintf(lines[2], 48, "idf %s", d->idf_ver);
    snprintf(lines[3], 48, "mac %02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(lines[4], 48, "rtc %s", have ? "ok" : "invalid");
    snprintf(lines[5], 48, "heap %u KB", (unsigned)(esp_get_free_heap_size() / 1024));
    snprintf(lines[6], 48, "psram %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    for (int i = 0; i < 7; i++) {
        lv_obj_t *l = lv_label_create(parent);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(i == 0 ? C_FG : C_DIM), 0);
        lv_label_set_text(l, lines[i]);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, 36, 100 + i * 40);
    }

    lv_obj_t *foot = lv_label_create(parent);
    lv_obj_set_style_text_font(foot, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(foot, lv_color_hex(0x3A3F46), 0);
    lv_label_set_text(foot, "410x502 AMOLED / ESP32-S3R8");
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -40);
}
