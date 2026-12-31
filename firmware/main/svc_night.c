#include "esp_log.h"
#include "esp_timer.h"
#include "svc_night.h"
#include "ui.h"
#include "watch_drivers.h"

static const char *TAG = "night";

static bool    s_active;
static int64_t s_t0_us;

void svc_night_init(void)
{
    s_active = false;
    wd_motor_set_muted(false);
}

bool svc_night_active(void)
{
    return s_active;
}

uint32_t svc_night_age_ms(void)
{
    if (!s_active) {
        return 0;
    }
    return (uint32_t)((esp_timer_get_time() - s_t0_us) / 1000);
}

void svc_night_enter(void)
{
    if (s_active) {
        return;
    }
    s_active = true;
    s_t0_us = esp_timer_get_time();
    /* Muting here, not in the UI handler, keeps it true no matter which screen
     * asked - the sheet, the app, or a console-driven test. */
    wd_motor_set_muted(true);
    ui_toast_for("press boot to wake", 5000);
    ESP_LOGI(TAG, "sleep mode on");
}

void svc_night_exit(void)
{
    if (!s_active) {
        return;
    }
    s_active = false;
    wd_motor_set_muted(false);
    ESP_LOGI(TAG, "sleep mode off");
}
