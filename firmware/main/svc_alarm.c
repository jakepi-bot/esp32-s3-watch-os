/* Wall-clock alarm. Lives outside any app page on purpose: a timer tied to the
 * Timer screen stops existing the moment the page closes, and an alarm that only
 * works while you are looking at it is not an alarm. */
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "settings.h"
#include "svc_alarm.h"
#include "svc_time.h"
#include "ui.h"
#include "watch_drivers.h"

static const char *TAG = "alarm";

static bool s_ringing;
static int s_fired_yday = -1;      /* don't fire twice on the same day */
static esp_timer_handle_t s_ring;  /* repeats the buzz while ringing */
static esp_timer_handle_t s_giveup;

static void giveup_cb(void *arg)
{
    (void)arg;
    if (s_ringing) {
        ESP_LOGW(TAG, "nobody stopped it, giving up after 3 min");
        svc_alarm_stop();
    }
}

static void ring_cb(void *arg)
{
    (void)arg;
    if (!s_ringing) {
        return;
    }
    if (g_settings.vibe_on) {
        wd_motor_play_urgent(WD_HAPTIC_LONG);
    }
}

void svc_alarm_init(void)
{
    esp_timer_create_args_t r = {.callback = ring_cb, .name = "alarm_ring"};
    if (esp_timer_create(&r, &s_ring) != ESP_OK) {
        ESP_LOGE(TAG, "cannot create ring timer");
    }
    esp_timer_create_args_t g = {.callback = giveup_cb, .name = "alarm_giveup"};
    if (esp_timer_create(&g, &s_giveup) != ESP_OK) {
        ESP_LOGE(TAG, "cannot create giveup timer");
    }
}

static void fire(void)
{
    s_ringing = true;
    ESP_LOGI(TAG, "ringing %02u:%02u, vibe=%d", g_settings.alarm_hh, g_settings.alarm_mm,
             g_settings.vibe_on);
    if (g_settings.vibe_on) {
        wd_motor_play_urgent(WD_HAPTIC_LONG);
    }
    if (s_ring) {
        esp_timer_start_periodic(s_ring, 2500ULL * 1000);
    }
    if (s_giveup) {
        esp_timer_start_once(s_giveup, 180ULL * 1000 * 1000);
    }
    /* No LVGL here: this runs on the poll task, and building widgets without the
     * display lock corrupts the render. main syncs the overlay to s_ringing instead. */
}

void svc_alarm_fire_now(void)
{
    if (!s_ringing) {
        fire();
    }
}

void svc_alarm_poll(void)
{
    struct tm now;
    if (!svc_time_now(&now)) {
        return;
    }
    if (s_ringing || !g_settings.alarm_on) {
        return;
    }
    if (now.tm_yday == s_fired_yday) {
        return;
    }
    if (now.tm_hour != g_settings.alarm_hh || now.tm_min != g_settings.alarm_mm) {
        return;
    }

    s_fired_yday = now.tm_yday;
    fire();
}

void svc_alarm_stop(void)
{
    if (!s_ringing) {
        wd_motor_stop();
        return;
    }
    s_ringing = false;
    if (s_ring) {
        esp_timer_stop(s_ring);
    }
    if (s_giveup) {
        esp_timer_stop(s_giveup);
    }
    wd_motor_stop();
    ESP_LOGI(TAG, "stopped");
}

bool svc_alarm_ringing(void)
{
    return s_ringing;
}
