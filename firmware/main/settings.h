#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define WD_SSID_MAX 33
#define WD_PASS_MAX 65

typedef struct {
    uint8_t face;            /* index into the face table */
    uint8_t brightness;      /* 10..100 % */
    bool    use_24h;
    bool    show_seconds;
    bool    vibe_on;         /* vibration motor */
    bool    wifi_on;         /* radio enabled at boot */
    bool    bt_on;           /* bluetooth enabled at boot */
    int16_t tz_offset_min;   /* minutes east of UTC, e.g. -360 = CST */
    uint8_t vibe_pct;        /* buzz strength, 0..100 % */
    uint8_t wake_sens;       /* 0..100, higher wakes on a smaller movement */
    uint8_t screen_to;       /* 0 = 5 s, 1 = 15 s, 2 = never */
    bool    alarm_on;
    uint8_t alarm_hh;        /* 0..23, local time */
    uint8_t alarm_mm;        /* 0..59 */
    char    wifi_ssid[WD_SSID_MAX];   /* last joined network, "" = none */
    char    hermes_url[96];           /* voice-note ingest endpoint */
} settings_t;

extern settings_t g_settings;

esp_err_t settings_load(void);
esp_err_t settings_save(void);

/* Stored separately in NVS so it never rides along in a settings dump. */
esp_err_t settings_set_wifi_password(const char *pass);
esp_err_t settings_get_wifi_password(char *out, size_t len);

/* The device token for the Hermes voice-note endpoint, kept out of the main blob. */
esp_err_t settings_set_hermes_token(const char *token);
esp_err_t settings_get_hermes_token(char *out, size_t len);
