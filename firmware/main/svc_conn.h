#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define WD_SCAN_MAX 16

typedef struct {
    char     ssid[33];
    int8_t   rssi;
    uint8_t  auth;      /* wifi_auth_mode_t */
} wd_ap_t;

/* ---- wifi ---- */
esp_err_t wd_conn_init(void);
bool wd_conn_wifi_enabled(void);
/* Long transfers keep the station up past the idle window: call this while one is in
 * flight, or the watchdog switches Wi-Fi off underneath it. */
void wd_conn_wifi_note_use(void);
esp_err_t wd_conn_wifi_set_enabled(bool on);
#define WD_WIFI_RETRIES 5
typedef enum { WD_WIFI_IDLE, WD_WIFI_CONNECTING, WD_WIFI_CONNECTED, WD_WIFI_FAILED } wd_wifi_state_t;
wd_wifi_state_t wd_conn_wifi_state(void);
const char *wd_conn_wifi_state_text(void);
bool      wd_conn_wifi_connected(void);
const char *wd_conn_wifi_ip(void);
int       wd_conn_wifi_rssi(void);
esp_err_t wd_conn_wifi_join(const char *ssid, const char *pass);
/* Wi-Fi is on demand: bring it up, join the stored network, wait for an IP, and let
 * it fall back off on its own when nothing else needs it. */
bool      wd_conn_wifi_ensure(int timeout_ms);

/* Scan runs in its own task; poll it rather than blocking the UI. */
void wd_conn_coex_yield_to_bt(void);   /* no scan/join in flight: bias back to balance */
/* A phone is connected over BLE. Wi-Fi association must stand down completely for the
 * duration: a join retry takes the shared radio for seconds at a time and the BLE link
 * dies at 0x3E "connection failed to be established" before SMP can even start. */
void wd_conn_ble_link(bool up);
void wd_conn_scan_start(void);
bool wd_conn_scan_busy(void);
int  wd_conn_scan_hold_ms(void);
int  wd_conn_wifi_retries(void);
int  wd_conn_wifi_reason(void);    /* last WIFI_EVENT_STA_DISCONNECTED reason */   /* 0 when joins are not being held off */
uint32_t wd_conn_scan_generation(void);          /* bumps when a scan completes */
int  wd_conn_scan_results(wd_ap_t *out, int max); /* copy out, newest scan */

/* ---- bluetooth ---- */
bool wd_conn_bt_enabled(void);
esp_err_t wd_conn_bt_set_enabled(bool on);
void wd_conn_bt_note(bool on);
void wd_conn_set_bt_switch(void (*fn)(bool on));
