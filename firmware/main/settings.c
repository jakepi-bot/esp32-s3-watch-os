#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "settings.h"

static const char *TAG = "settings";
#define NS      "watch"
#define NS_SEC  "watchsec"

settings_t g_settings = {
    .face = 0,
    .brightness = 70,
    .use_24h = true,
    .show_seconds = false,
    .vibe_on = true,
    .wifi_on = false,
    .bt_on = true,
    .tz_offset_min = -360,
    .vibe_pct = 70,
    .wake_sens = 50,     /* 850 mg: 2.4x the old 350 mg trigger, still under a wrist turn */
    .screen_to = 1,
    .alarm_on = false,
    .alarm_hh = 6,
    .alarm_mm = 0,
    .wifi_ssid = "",
    .hermes_url = "",
};

static size_t strnlen_safe(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && s[i]) {
        i++;
    }
    return i;
}

esp_err_t settings_load(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "no saved settings, using defaults");
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    uint8_t u8;
    int16_t i16;
    size_t len;
    if (nvs_get_u8(h, "face", &u8) == ESP_OK) g_settings.face = u8;
    if (nvs_get_u8(h, "bright", &u8) == ESP_OK) g_settings.brightness = u8;
    if (nvs_get_u8(h, "h24", &u8) == ESP_OK) g_settings.use_24h = u8;
    if (nvs_get_u8(h, "secs", &u8) == ESP_OK) g_settings.show_seconds = u8;
    if (nvs_get_u8(h, "vibe", &u8) == ESP_OK) g_settings.vibe_on = u8;
    if (nvs_get_u8(h, "wifi", &u8) == ESP_OK) g_settings.wifi_on = u8;
    if (nvs_get_u8(h, "bt", &u8) == ESP_OK) g_settings.bt_on = u8;
    if (nvs_get_i16(h, "tz", &i16) == ESP_OK) g_settings.tz_offset_min = i16;
    if (nvs_get_u8(h, "vibeP", &u8) == ESP_OK) g_settings.vibe_pct = u8;
    if (nvs_get_u8(h, "wakeS", &u8) == ESP_OK) g_settings.wake_sens = u8;
    if (nvs_get_u8(h, "scrTO", &u8) == ESP_OK) g_settings.screen_to = u8;
    if (nvs_get_u8(h, "alrmOn", &u8) == ESP_OK) g_settings.alarm_on = u8;
    if (nvs_get_u8(h, "alrmH", &u8) == ESP_OK && u8 < 24) g_settings.alarm_hh = u8;
    if (nvs_get_u8(h, "alrmM", &u8) == ESP_OK && u8 < 60) g_settings.alarm_mm = u8;

    len = sizeof(g_settings.wifi_ssid);
    if (nvs_get_str(h, "ssid", g_settings.wifi_ssid, &len) != ESP_OK) {
        g_settings.wifi_ssid[0] = '\0';
    }
    len = sizeof(g_settings.hermes_url);
    if (nvs_get_str(h, "hurl", g_settings.hermes_url, &len) != ESP_OK) {
        g_settings.hermes_url[0] = '\0';
    }
    nvs_close(h);
    ESP_LOGI(TAG, "wake_sens=%u screen_to=%u", g_settings.wake_sens, g_settings.screen_to);
    ESP_LOGI(TAG, "loaded face=%u bright=%u h24=%d vibe=%d wifi=%d bt=%d tz=%d ssid=%s",
             g_settings.face, g_settings.brightness, g_settings.use_24h,
             g_settings.vibe_on, g_settings.wifi_on, g_settings.bt_on,
             g_settings.tz_offset_min, g_settings.wifi_ssid);
    return ESP_OK;
}

esp_err_t settings_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "settings nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }
    nvs_set_u8(h, "face", g_settings.face);
    nvs_set_u8(h, "bright", g_settings.brightness);
    nvs_set_u8(h, "h24", g_settings.use_24h);
    nvs_set_u8(h, "secs", g_settings.show_seconds);
    nvs_set_u8(h, "vibe", g_settings.vibe_on);
    nvs_set_u8(h, "wifi", g_settings.wifi_on);
    nvs_set_u8(h, "bt", g_settings.bt_on);
    nvs_set_i16(h, "tz", g_settings.tz_offset_min);
    nvs_set_u8(h, "vibeP", g_settings.vibe_pct);
    nvs_set_u8(h, "wakeS", g_settings.wake_sens);
    nvs_set_u8(h, "scrTO", g_settings.screen_to);
    nvs_set_u8(h, "alrmOn", g_settings.alarm_on);
    nvs_set_u8(h, "alrmH", g_settings.alarm_hh);
    nvs_set_u8(h, "alrmM", g_settings.alarm_mm);
    nvs_set_str(h, "ssid", g_settings.wifi_ssid);
    nvs_set_str(h, "hurl", g_settings.hermes_url);
    err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        /* Silent since day one: a full or damaged NVS looked exactly like "settings
         * do not persist" with nothing in the log to say why. */
        ESP_LOGE(TAG, "settings_save failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t settings_set_wifi_password(const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SEC, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (pass && pass[0]) {
        err = nvs_set_str(h, "wpass", pass);
    } else {
        err = nvs_erase_key(h, "wpass");
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_get_wifi_password(char *out, size_t len)
{
    if (!out || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SEC, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_get_str(h, "wpass", out, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        out[0] = '\0';
    }
    return err;
}

esp_err_t settings_set_hermes_token(const char *token)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SEC, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (token && token[0]) {
        err = nvs_set_str(h, "htoken", token);
    } else {
        err = nvs_erase_key(h, "htoken");
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_get_hermes_token(char *out, size_t len)
{
    if (!out || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SEC, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_get_str(h, "htoken", out, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        out[0] = '\0';
    }
    return err;
}
