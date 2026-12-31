/* Connectivity: Wi-Fi station control and scan, plus the BLE on/off switch.
 *
 * The UI never blocks on the radio: scans run in their own task and publish a
 * generation counter that the settings screen polls.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_coexist.h"
#include "settings.h"
#include "svc_conn.h"
#include "svc_ancs.h"
#include "svc_ancs.h"

static const char *TAG = "conn";

static bool s_inited;
static bool s_wifi_on;
static volatile int s_state;            /* wd_wifi_state_t */
static esp_timer_handle_t s_coex_timer;
static void coex_guard_cb(void *arg);
static esp_timer_handle_t s_coex_win;   /* short PREFER_WIFI window around one attempt */
static void coex_window_end(void *arg);
static void coex_prefer_wifi_briefly(void);
/* Set while a BLE central is connected. Every Wi-Fi path below checks it: the phone's
 * link is the one job that cannot be retried, and a join that keeps failing will eat
 * it every time. */
static volatile bool s_ble_link;
/* Wi-Fi is parked (driver stopped) because a phone is on the BLE link. Only restored
 * if it was us that parked it, never if someone turned Wi-Fi off by hand. */
static bool s_wifi_parked;
static esp_timer_handle_t s_park_timer;
static void ble_park_cb(void *arg);
static volatile int s_reason;           /* last wifi_err_reason_t */
static volatile int s_retries;
static char s_want_ssid[33];
static char s_want_pass[65];
static volatile bool s_want_valid;
/* Last time something actually wanted the network; see the watchdog in coex_guard_cb. */
static volatile int64_t s_wifi_use_us;
static esp_timer_handle_t s_retry_timer;
static volatile bool s_connected;
static char s_ip[16] = "0.0.0.0";
static volatile int s_rssi;
static SemaphoreHandle_t s_lock;

static wd_ap_t s_aps[WD_SCAN_MAX];
static int s_ap_count;
static volatile bool s_scanning;
static SemaphoreHandle_t s_scan_req;
static void scan_task(void *arg);
static volatile uint32_t s_gen;

static int64_t s_scan_hold_until;   /* a scan owns the radio until this time */
#define SCAN_HOLD_US (12LL * 1000 * 1000)   /* a scan that never reported must not block joins forever */
static int s_backoff_s;   /* grows once the fast retries are spent */
static bool s_ever_connected;   /* has this boot ever been on a network */
static int64_t s_fail_since;   /* first failure of the current run */      /* failed driver rebuilds since the last good join */
static esp_err_t apply_join(void);

static void arm_retry(uint32_t ms)
{
    if (!s_retry_timer) {
        return;
    }
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, (uint64_t)ms * 1000);
}

static esp_err_t apply_join(void);
static esp_err_t reconnect(void);

static void retry_cb(void *arg)
{
    (void)arg;
    if (wd_ancs_connected() && s_want_valid && !s_connected) {
        /* keep the link for the phone; the join can wait a few seconds */
        if (s_retry_timer) {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, 15ULL * 1000 * 1000);
        }
        return;
    }
    if (s_scanning && esp_timer_get_time() < s_scan_hold_until) {
        /* do not fight the scan for the radio; come back when it is done */
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, 2ULL * 1000 * 1000);
        return;
    }
    if (s_ever_connected && s_fail_since && !s_ble_link &&
        esp_timer_get_time() - s_fail_since > (5LL * 60 * 1000000)) {
        /* Online earlier this boot, then no join for five minutes: the station is
         * wedged and only a restart clears it. Long enough that the UI still shows
         * the failure (and why) before the watch reboots itself. */
        ESP_LOGE(TAG, "no join for five minutes, restarting the watch");
        esp_restart();
    }
    if (s_ble_link) {
        /* A phone is on the link. Do not start an association that would take the
         * radio away from it; try again a little later. */
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, 3ULL * 1000 * 1000);
        return;
    }
    if (s_wifi_on && s_want_valid && !s_connected) {
        ESP_LOGI(TAG, "retrying %s (attempt %d)", s_want_ssid, s_retries);
        /* only reconnect: re-applying the config while the driver is still tearing
         * down the previous attempt fails with ESP_ERR_WIFI_STATE and killed the
         * retry chain, leaving the UI stuck on "Connecting..." forever */
        reconnect();
    }
}

static void event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            /* the radio comes up asynchronously; a join requested while it was
             * still starting is applied here instead of being lost */
            ESP_LOGI(TAG, "sta started");
            if (s_want_valid && !s_connected) {
                apply_join();
            }
        } else if (id == WIFI_EVENT_STA_CONNECTED) {
            ESP_LOGI(TAG, "sta connected, waiting for ip");
            s_retries = 0;
            s_state = 1;
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
            s_connected = false;
            s_rssi = 0;
            strcpy(s_ip, "0.0.0.0");
            s_reason = d ? d->reason : 0;
            if (!s_fail_since) {
                s_fail_since = esp_timer_get_time();
            }
            ESP_LOGW(TAG, "sta disconnected, reason %d (attempt %d)", s_reason, s_retries);
            if (!s_want_valid || !s_wifi_on) {
                s_state = 0;
            } else if (++s_retries <= WD_WIFI_RETRIES) {
                s_state = 1;
                /* back off a little so a wrong password does not hammer the AP */
                esp_timer_stop(s_retry_timer);
                esp_timer_start_once(s_retry_timer, 1500 * 1000);
            } else {
                /* Do not give up for good. A join at boot often fails while the
                 * radio is still settling, and an AP comes back after a router
                 * reboot; stopping dead meant the watch sat on "Network not found"
                 * until someone touched it. Keep trying, slowly, with a ceiling so
                 * a wrong password does not hammer the AP forever. */
                s_state = 3;   /* shown as failed, but still on the case */
                if (s_backoff_s == 0) {
                    s_backoff_s = 5;
                } else if (s_retries >= 8) {
                    /* Wi-Fi is optional on this watch and BLE is not. A station that
                     * has failed eight times is either the wrong password or an AP
                     * that is refusing us, and retrying it every minute keeps the
                     * shared radio busy enough to break phone pairing. Back right
                     * off and let the radio belong to Bluetooth. */
                    s_backoff_s = 300;
                } else {
                    s_backoff_s = s_backoff_s < 60 ? s_backoff_s * 2 : 60;
                }
                esp_timer_stop(s_retry_timer);
                esp_timer_start_once(s_retry_timer, (uint64_t)s_backoff_s * 1000000);
                ESP_LOGW(TAG, "no join after %d attempts, retrying in %d s",
                         s_retries - 1, s_backoff_s);
                /* Past a certain point the station stops scanning and stops
                 * answering assoc requests, and nothing short of a power cycle
                 * clears it: esp_wifi_deinit/init does not, turning BT off does
                 * not. Restart ourselves, but only if this boot has been on a
                 * network - otherwise a genuinely absent AP would reboot-loop. */
                if (s_ever_connected && s_retries >= 12) {
                    ESP_LOGE(TAG, "station wedged after %d attempts, restarting",
                             s_retries);
                    esp_restart();
                }
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_ever_connected = true;
        s_fail_since = 0;
        s_state = 2;
        s_retries = 0;
        s_backoff_s = 0;
        esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
        /* Credentials are saved only now, once the join has actually worked.
         * Persisting on the *attempt* meant any failed or mistyped join replaced
         * the working network in NVS, so the watch booted reaching for a network
         * that does not exist and looked like it had lost Wi-Fi. */
        char stored_pw[65];
        settings_get_wifi_password(stored_pw, sizeof(stored_pw));
        if (s_want_valid &&
            (strcmp(g_settings.wifi_ssid, s_want_ssid) != 0 ||
             strcmp(stored_pw, s_want_pass) != 0)) {
            snprintf(g_settings.wifi_ssid, sizeof(g_settings.wifi_ssid), "%s", s_want_ssid);
            settings_set_wifi_password(s_want_pass);
            settings_save();
            ESP_LOGI(TAG, "saved credentials for %s", s_want_ssid);
        }
        ESP_LOGI(TAG, "got ip %s", s_ip);
        wd_conn_wifi_note_use();   /* a fresh association gets its full window */
    }
}

esp_err_t wd_conn_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_scan_req = xSemaphoreCreateBinary();
    esp_timer_create_args_t coex = {.callback = coex_guard_cb, .name = "coex_guard"};
    if (esp_timer_create(&coex, &s_coex_timer) == ESP_OK) {
        esp_timer_start_periodic(s_coex_timer, 5ULL * 1000 * 1000);
    }
    esp_timer_create_args_t park = {.callback = ble_park_cb, .name = "ble_park"};
    esp_timer_create(&park, &s_park_timer);
    esp_timer_create_args_t win = {.callback = coex_window_end, .name = "coex_win"};
    esp_timer_create(&win, &s_coex_win);
    xTaskCreate(scan_task, "wifi_scan", 4096, NULL, 3, NULL);
    esp_timer_create_args_t ta = {.callback = retry_cb, .name = "wifi_rejoin"};
    esp_timer_create(&ta, &s_retry_timer);

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    if (!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) {
        esp_netif_create_default_wifi_sta();
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi init failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_cb, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_cb, NULL);

    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ps config: %s", esp_err_to_name(err));
    }
    s_inited = true;
    ESP_LOGI(TAG, "wifi stack ready (radio off)");
    return ESP_OK;
}

bool wd_conn_wifi_enabled(void) { return s_wifi_on; }

esp_err_t wd_conn_wifi_set_enabled(bool on)
{
    if (on == s_wifi_on) {
        return ESP_OK;
    }
    esp_err_t err;
    if (on) {
        err = esp_wifi_start();
        if (err == ESP_OK) {
            s_wifi_on = true;
            /* Deliberately NOT refreshing s_wifi_use_us here: the rejoin retry calls this
             * every few seconds while an AP is unreachable, and each refresh would restart
             * the idle window, so the watchdog would never fire on exactly the condition it
             * exists for. Intent is recorded by the callers that mean it - a user toggle, an
             * upload, or a successful association. */
            /* Modem sleep keeps the association but the AP stops answering for us:
             * the watch still reports an IP while every connect() times out. */
            esp_wifi_set_ps(WIFI_PS_NONE);
            ESP_LOGI(TAG, "wifi on");
            /* Turning the radio back on must put the watch back on the network it
             * was on. Disabling cleared the target, so without this the UI sat on
             * "Not connected" until someone typed the password again. */
            if (g_settings.wifi_ssid[0] && !s_want_valid) {
                char pw[65];
                settings_get_wifi_password(pw, sizeof(pw));
                snprintf(s_want_ssid, sizeof(s_want_ssid), "%s", g_settings.wifi_ssid);
                snprintf(s_want_pass, sizeof(s_want_pass), "%s", pw);
                s_want_valid = true;
                s_retries = 0;
                s_backoff_s = 0;
                s_state = 1;
                if (s_retry_timer) {
                    esp_timer_stop(s_retry_timer);
                    esp_timer_start_once(s_retry_timer, 1200ULL * 1000);
                }
            }
        }
    } else {
        esp_wifi_disconnect();
        err = esp_wifi_stop();
        if (err == ESP_OK) {
            s_wifi_on = false;
            s_connected = false;
            s_want_valid = false;
            s_state = 0;
            strcpy(s_ip, "0.0.0.0");
            ESP_LOGI(TAG, "wifi off");
        }
    }
    return err;
}

bool wd_conn_wifi_connected(void) { return s_connected; }
const char *wd_conn_wifi_ip(void) { return s_ip; }

int wd_conn_wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (!s_wifi_on || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}

/* Push the remembered credentials at the station and start connecting. */
static esp_err_t apply_join(void)
{
    wifi_config_t wc = {0};
    /* explicit copy: the station fields are fixed 32/64 byte arrays and snprintf
     * into them trips -Wformat-truncation because they may not NUL-terminate */
    memcpy(wc.sta.ssid, s_want_ssid, strnlen(s_want_ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, s_want_pass, strnlen(s_want_pass, sizeof(wc.sta.password)));
    /* OPEN here means "any security the AP offers". Pinning WPA2_PSK made the
     * connect scan skip WPA3 and WPA2/WPA3 mixed networks entirely. */
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wc.sta.pmf_cfg.capable = true;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err != ESP_OK && err != ESP_ERR_WIFI_STATE) {
        ESP_LOGE(TAG, "set_config: %s", esp_err_to_name(err));
        return err;
    }
    if (s_connected) {
        esp_wifi_disconnect();   /* only needed when we are actually on a network */
    }
    return reconnect();
}

static esp_err_t reconnect(void)
{
    /* An association is a scan: with the default preference the connect scan
     * misses the AP entirely and the watch reports "Network not found" for a
     * network it can list by hand. Bounded, so a retry storm cannot hold it. */
    coex_prefer_wifi_briefly();
    esp_err_t err = esp_wifi_connect();
    if (err == ESP_ERR_WIFI_STATE) {
        /* already connecting, or still tearing the last attempt down. Either way no
         * event is guaranteed to arrive, and a dropped connect() used to leave the
         * watch sitting on "failed" with nothing ever trying again. */
        arm_retry(800);
        return ESP_OK;
    }
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGE(TAG, "reconnect: %s", esp_err_to_name(err));
    }
    return err == ESP_ERR_WIFI_NOT_STARTED ? ESP_OK : err;
}

/* Releases an on-demand Wi-Fi session once the work that needed it has finished. */
static esp_timer_handle_t s_od_timer;

static void od_off_cb(void *arg)
{
    (void)arg;
    if (wd_conn_wifi_connected() || wd_conn_wifi_enabled()) {
        ESP_LOGI(TAG, "on-demand wi-fi done, radio off");
        wd_conn_wifi_set_enabled(false);
    }
}

bool wd_conn_wifi_ensure(int timeout_ms)
{
    if (!wd_conn_wifi_connected()) {
        if (wd_conn_wifi_set_enabled(true) != ESP_OK) {
            return false;
        }
        if (g_settings.wifi_ssid[0]) {
            char pw[WD_PASS_MAX] = {0};
            settings_get_wifi_password(pw, sizeof(pw));
            wd_conn_wifi_join(g_settings.wifi_ssid, pw);
            memset(pw, 0, sizeof(pw));
        }
        for (int waited = 0; waited < timeout_ms; waited += 100) {
            if (wd_conn_wifi_connected()) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (!wd_conn_wifi_connected()) {
            ESP_LOGW(TAG, "on-demand wi-fi: no ip after %d ms", timeout_ms);
            wd_conn_wifi_set_enabled(false);
            return false;
        }
    }
    if (!s_od_timer) {
        const esp_timer_create_args_t a = {.callback = od_off_cb, .name = "od_wifi"};
        esp_timer_create(&a, &s_od_timer);
    }
    if (s_od_timer) {
        esp_timer_stop(s_od_timer);
        esp_timer_start_once(s_od_timer, 90ULL * 1000 * 1000);
    }
    return true;
}

esp_err_t wd_conn_wifi_join(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_want_ssid, sizeof(s_want_ssid), "%s", ssid);
    snprintf(s_want_pass, sizeof(s_want_pass), "%s", pass ? pass : "");
    s_want_valid = true;
    s_retries = 0;
    s_backoff_s = 0;   /* a manual join must not inherit the grown retry delay */
    s_reason = 0;
    s_state = 1;   /* connecting - the UI now has something to show */

    if (!s_wifi_on) {
        esp_err_t e = wd_conn_wifi_set_enabled(true);
        if (e != ESP_OK) {
            s_state = 3;
            return e;
        }
    }
    /* a join is a scan plus an association: same starvation applies */
    coex_prefer_wifi_briefly();
    ESP_LOGI(TAG, "joining %s", s_want_ssid);
    if (s_ever_connected && s_retries >= 10) {
        /* asked to rejoin while wedged: the radio will not come back without a
         * restart, and waiting for the retry counter to climb takes minutes */
        ESP_LOGE(TAG, "station wedged, restarting instead of retrying");
        esp_restart();
    }
    /* A manual join is applied directly: it sets fresh credentials and a fresh
     * driver config, which is what makes it work after a run of failures. Sending
     * it down the rebuild path made a rejoin take minutes instead of seconds. */
    /* If the station has not finished starting, ESP_ERR_WIFI_NOT_STARTED is
     * expected and harmless: STA_START applies the same credentials. */
    esp_err_t err = apply_join();
    if (!s_connected) {
        arm_retry(1500);   /* a join always has a next attempt behind it */
    }
    return err == ESP_ERR_WIFI_NOT_STARTED ? ESP_OK : err;
}

/* The coexistence preference is sticky: leaving it on PREFER_WIFI because a join
 * was pending starves the shared radio, and a BLE link opened in that state dies
 * at 0x3E "connection failed to be established" within a few hundred ms. That is
 * invisible from the watch UI and looks exactly like "it will not connect any
 * more". Nothing but an active scan or an in-flight join justifies the bias. */
/* Preferring Wi-Fi for the whole of a retry storm starves the shared radio and a
 * BLE link either never establishes or its SMP stalls mid-pairing. The bias is only
 * needed for the couple of seconds an association actually takes. */
static void coex_window_end(void *arg)
{
    (void)arg;
    if (!s_scanning) {
        esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
    }
}

static void coex_prefer_wifi_briefly(void)
{
    if (s_ble_link) {
        /* A live phone link outranks a join attempt. Taking the radio here is exactly
         * how the BLE link died mid-pairing in the first place. */
        return;
    }
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
    if (s_coex_win) {
        esp_timer_stop(s_coex_win);
        esp_timer_start_once(s_coex_win, 3ULL * 1000 * 1000);
    }
}

void wd_conn_ble_link(bool up)
{
    s_ble_link = up;
    /* Called from the NimBLE host task: hand the work to a timer rather than blocking
     * the host for the ~200 ms a driver stop takes. */
    if (s_park_timer) {
        esp_timer_stop(s_park_timer);
        esp_timer_start_once(s_park_timer, 10ULL * 1000);
    }
    if (up) {
        esp_coex_preference_set(ESP_COEX_PREFER_BT);
        /* Stopping the retry timer is not enough: an association already in flight
         * keeps the shared radio for its full multi-second timeout, which is exactly
         * the window the pairing exchange needs. Measured directly - pairing completes
         * with the station down and fails at 0x205 every time while a join to an
         * unreachable AP is retrying. Tear the attempt down instead of racing it. */
        if (s_wifi_on && !s_connected) {
            esp_wifi_disconnect();
        }
    } else {
        if (!s_scanning) {
            esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
        }
        if (s_wifi_on && !s_connected && s_want_valid && s_retry_timer) {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, 4ULL * 1000 * 1000);
        }
    }
}

static void ble_park_cb(void *arg)
{
    (void)arg;
    if (s_ble_link) {
        /* Parking only when there is nothing to lose: an established association is
         * left alone, a failing one is what starves the pairing exchange. */
        if (s_wifi_on && !s_connected) {
            if (wd_conn_wifi_set_enabled(false) == ESP_OK) {
                s_wifi_parked = true;
                ESP_LOGI(TAG, "wifi parked while a phone is connected");
            }
        }
    } else if (s_wifi_parked) {
        s_wifi_parked = false;
        wd_conn_wifi_set_enabled(true);
        ESP_LOGI(TAG, "wifi restored after the phone link closed");
    }
}

void wd_conn_coex_yield_to_bt(void)
{
    if (!s_scanning) {
        /* A live phone link is the watch's only job that cannot be retried: the
         * pairing exchange is a few hundred ms and a Wi-Fi join that keeps failing
         * will happily eat it. BLE wins while a phone is connected. */
        esp_coex_preference_set(ESP_COEX_PREFER_BT);
    }
}

/* Wi-Fi left running is not a small leak: the driver holds APB_FREQ_MAX while the
 * station is up, and under that lock light sleep cannot be entered at all. Measured on
 * this board: 58% of wall time at 80 MHz with the APB clock on, and the battery trace
 * at -195 mV/h - about ten times the idle figure the other subsystems predict. One
 * upload path that returns early is enough to leave it up for days, so no caller is
 * trusted to switch it off: an idle station switches itself off. */
#define WIFI_IDLE_OFF_US (150LL * 1000 * 1000)

void wd_conn_wifi_note_use(void) { s_wifi_use_us = esp_timer_get_time(); }

static void coex_guard_cb(void *arg)
{
    (void)arg;
    if (s_wifi_on && !s_scanning &&
        esp_timer_get_time() - s_wifi_use_us > WIFI_IDLE_OFF_US) {
        ESP_LOGI(TAG, "wifi idle, stopping the station");
        wd_conn_wifi_set_enabled(false);
        g_settings.wifi_on = false;   /* and not back on at the next boot */
        settings_save();
        return;
    }
    if (s_scanning) {
        return;
    }
    esp_coex_preference_set(wd_ancs_connected() ? ESP_COEX_PREFER_BT
                                                : ESP_COEX_PREFER_BALANCE);
}

wd_wifi_state_t wd_conn_wifi_state(void) { return (wd_wifi_state_t)s_state; }

/* Human text for the link page. Kept here so the reason codes stay in one place. */
const char *wd_conn_wifi_state_text(void)
{
    if (s_connected) {
        return "Connected";
    }
    switch (s_state) {
    case 1: return "Connecting...";
    case 3:
        switch (s_reason) {
        case 15:  return "Wrong password";
        case 201: return "Network not found";
        case 202: return "Auth failed";
        case 204: return "Handshake timeout";
        case 205: return "Rejected by router";
        case 2:   return "Auth expired";
        default:  return "Connection failed";
        }
    default: return "Not connected";
    }
}

/* ---------- scan ---------- */

static void scan_task(void *arg)
{
    (void)arg;
    for (;;) {
    xSemaphoreTake(s_scan_req, portMAX_DELAY);
    /* BLE advertising holds the shared radio most of the time on the S3, and with
     * the default BALANCE preference a 120 ms-per-channel scan comes back with
     * nothing at all while the watch is advertising. Hand the radio to Wi-Fi for
     * the duration, then hand it back. */
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
    wd_ancs_adv_pause(true);   /* stop advertising outright while we scan */
    wifi_scan_config_t sc = {.show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE};
    sc.scan_time.active.min = 40;   /* default 0/120 samples too few beacons while BLE advertises */
    sc.scan_time.active.max = 220;
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    /* The first scan after boot can come back empty while the driver settles, which
     * reads as "the watch cannot see any networks". One automatic retry 900 ms later
     * costs nothing and removes that. */
    if (err == ESP_OK) {
        uint16_t probe = 0;
        if (esp_wifi_scan_get_ap_num(&probe) == ESP_OK && probe == 0) {
            vTaskDelay(pdMS_TO_TICKS(900));
            esp_wifi_scan_start(&sc, true);
        }
    }
    if (err == ESP_OK) {
        uint16_t n = WD_SCAN_MAX;
        wifi_ap_record_t *recs = calloc(WD_SCAN_MAX, sizeof(wifi_ap_record_t));
        if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
            if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
            s_ap_count = 0;
            for (int i = 0; i < n && i < WD_SCAN_MAX; i++) {
                if (!recs[i].ssid[0]) {
                    continue;
                }
                /* de-dupe by ssid, keep the strongest */
                int found = -1;
                for (int j = 0; j < s_ap_count; j++) {
                    if (strcmp(s_aps[j].ssid, (char *)recs[i].ssid) == 0) {
                        found = j;
                        break;
                    }
                }
                if (found >= 0) {
                    if (recs[i].rssi > s_aps[found].rssi) {
                        s_aps[found].rssi = recs[i].rssi;
                        s_aps[found].auth = recs[i].authmode;
                    }
                    continue;
                }
                snprintf(s_aps[s_ap_count].ssid, sizeof(s_aps[0].ssid), "%s",
                         (char *)recs[i].ssid);
                s_aps[s_ap_count].rssi = recs[i].rssi;
                s_aps[s_ap_count].auth = recs[i].authmode;
                s_ap_count++;
            }
            if (s_lock) xSemaphoreGive(s_lock);
        }
        free(recs);
        ESP_LOGI(TAG, "scan done, %d networks", s_ap_count);
    } else {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
    }
    wd_ancs_adv_pause(false);
    /* hand the radio back only once the watch is actually on a network; if a join
     * is still wanted, it needs the radio more than advertising does */
    esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
    s_gen++;
    s_scanning = false;
    s_scan_hold_until = 0;
    /* pick the join back up now that the radio is free */
    if (!s_connected && s_want_valid && s_retry_timer) {
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, 3ULL * 1000 * 1000);
    }
    }   /* for (;;) */
}

void wd_conn_scan_start(void)
{
    /* A BLE link is the one thing on this watch that cannot be retried: while a
     * phone is connected, a scan starves the shared radio and the SMP exchange
     * stalls mid-pairing. Wi-Fi can wait; a failed pairing costs the user their
     * notifications. */
    if (wd_ancs_connected()) {
        ESP_LOGI(TAG, "scan deferred: a BLE link is up");
        return;
    }

    if (s_scanning) {
        return;
    }
    s_scanning = true;
    s_scan_hold_until = esp_timer_get_time() + SCAN_HOLD_US;
    /* esp_wifi_scan_start() refuses to run while the station is mid-association, and
     * a join that keeps failing retries forever. Without stepping out of the
     * association attempt a watch that cannot reach its stored AP also cannot list
     * any network at all - which is exactly how "it cannot scan for Wi-Fi" shows up.
     * The scan is the user asking for something; it wins, and the join resumes after. */
    if (s_retry_timer) {
        esp_timer_stop(s_retry_timer);
    }
    if (!s_connected) {
        esp_wifi_disconnect();   /* no-op/err when not associating; safe to call */
        /* give the driver a moment to leave the association state, otherwise the
         * "scan" returns the empty result of the aborted join scan */
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    xSemaphoreGive(s_scan_req);
}

bool wd_conn_scan_busy(void) { return s_scanning; }

int wd_conn_wifi_retries(void) { return s_retries; }

int wd_conn_wifi_reason(void) { return s_reason; }

int wd_conn_scan_hold_ms(void)
{
    int64_t d = s_scan_hold_until - esp_timer_get_time();
    return d > 0 ? (int)(d / 1000) : 0;
}
uint32_t wd_conn_scan_generation(void) { return s_gen; }

int wd_conn_scan_results(wd_ap_t *out, int max)
{
    int n = 0;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_ap_count < max ? s_ap_count : max;
    if (out) {
        memcpy(out, s_aps, sizeof(wd_ap_t) * (size_t)n);
    }
    if (s_lock) xSemaphoreGive(s_lock);
    return n;
}

/* ---------- bluetooth ---------- */

/* The BLE stack itself lives in svc_bt; this flag is what the settings screen and
 * the boot path read so a device with Bluetooth off never pays for the controller. */
static bool s_bt_on;
static void (*s_bt_switch)(bool on);

bool wd_conn_bt_enabled(void) { return s_bt_on; }
void wd_conn_bt_note(bool on) { s_bt_on = on; }
void wd_conn_set_bt_switch(void (*fn)(bool on)) { s_bt_switch = fn; }

esp_err_t wd_conn_bt_set_enabled(bool on)
{
    if (on == s_bt_on) {
        return ESP_OK;
    }
    s_bt_on = on;
    ESP_LOGI(TAG, "bluetooth %s", on ? "on" : "off");
    if (s_bt_switch) {
        s_bt_switch(on);
    }
    return ESP_OK;
}