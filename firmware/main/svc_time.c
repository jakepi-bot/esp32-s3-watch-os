#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "svc_conn.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"
#include "svc_time.h"
#include "watch_drivers.h"

static const char *TAG = "time";
static bool s_valid;

static volatile bool s_ntp_busy;
static time_t s_last_sync;

/* written by flash.sh each time we flash */
extern const long long watch_build_epoch;

/* newlib here has no timegm(); civil-from-days, Howard Hinnant's algorithm */
static time_t tm_to_epoch_utc(const struct tm *t)
{
    int y = t->tm_year + 1900;
    int m = t->tm_mon + 1;
    int d = t->tm_mday;
    int yy = y - (m <= 2);
    int era = (yy >= 0 ? yy : yy - 399) / 400;
    unsigned yoe = (unsigned)(yy - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = (long)era * 146097L + (long)doe - 719468L;
    return (time_t)days * 86400L + t->tm_hour * 3600L + t->tm_min * 60L + t->tm_sec;
}

void svc_time_init(void)
{
    struct tm utc;
    bool rtc_ok = wd_rtc_read(&utc);
    time_t rtc_now = rtc_ok ? tm_to_epoch_utc(&utc) : 0;

    if (rtc_ok) {
        ESP_LOGI(TAG, "RTC says %04d-%02d-%02d %02d:%02d:%02d UTC",
                 utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                 utc.tm_hour, utc.tm_min, utc.tm_sec);
    }

    /* Seed from the build-time UTC stamped in at flash (see flash.sh).
     * Rule: only seed when the RTC is implausible OR older than the firmware build.
     * The clock can never legitimately predate the image that set it, and a
     * network-synced clock is always ahead of it, so this never clobbers good time. */
    const time_t build = (time_t)watch_build_epoch;
    bool stale = !rtc_ok || rtc_now < 1600000000 || (build > 1600000000 && rtc_now < build);
    if (stale && build > 1600000000) {
        struct tm seed;
        if (gmtime_r(&build, &seed) && wd_rtc_write(&seed)) {
            ESP_LOGW(TAG, "RTC stale (%lld < %lld), seeded from build epoch",
                     (long long)rtc_now, (long long)build);
            rtc_now = build;
            rtc_ok = true;
        }
    }

    s_valid = rtc_ok && rtc_now > 1600000000;
    if (s_valid) {
        /* time(NULL) had drifted 16 minutes away from the RTC on its own: nothing was
         * setting the system clock. Keep the two together from boot onward. */
        struct timeval tv = { .tv_sec = rtc_now, .tv_usec = 0 };
        settimeofday(&tv, NULL);
    }
    ESP_LOGI(TAG, "rtc valid=%d epoch=%lld", s_valid, (long long)rtc_now);
}

bool svc_time_valid(void) { return s_valid; }

bool svc_time_ntp_busy(void) { return s_ntp_busy; }
time_t svc_time_last_sync(void) { return s_last_sync; }

long long svc_time_epoch_utc(void)
{
    struct tm utc;
    if (!wd_rtc_read(&utc)) {
        return 0;
    }
    return (long long)tm_to_epoch_utc(&utc);
}

/* RTC and the system clock move together: svc_time_now() reads the RTC, while
 * time(NULL) (notification ages) reads the system clock. Leaving one behind is how
 * "just now" turns into "56 years ago". */
bool svc_time_set_epoch(time_t utc)
{
    struct tm t;
    if (!gmtime_r(&utc, &t)) {
        return false;
    }
    if (!wd_rtc_write(&t)) {
        return false;
    }
    struct timeval tv = { .tv_sec = utc, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    s_valid = true;
    return true;
}

/* SNTP on its own task: the wait is a blocking poll, which must not run on the main
 * loop or the console. One sync is all it takes; esp_netif_sntp_deinit() leaves it
 * re-init-able for the next time the radio is free. */
static void ntp_task(void *arg)
{
    (void)arg;
    struct tm u;
    time_t rtc_before = 0;
    if (wd_rtc_read(&u)) {
        rtc_before = tm_to_epoch_utc(&u);
    }

    /* Wi-Fi is on demand and parked most of the time, so "connected" is not a
     * precondition: bring it up here, on this task, never on the UI thread. */
    if (!wd_conn_wifi_connected() && !wd_conn_wifi_ensure(12000)) {
        ESP_LOGW(TAG, "sntp: no wifi to sync over");
        s_ntp_busy = false;
        vTaskDelete(NULL);
        return;
    }

    /* Three tries: the first attempt right after associating often loses its DNS
     * lookup and times out, the second usually lands. Cheap to repeat, and the radio
     * is already up. */
    bool ok = false;
    esp_err_t err = ESP_OK;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        if (attempt) {
            vTaskDelay(pdMS_TO_TICKS(2500));
        }
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        cfg.start = true;
        err = esp_netif_sntp_init(&cfg);
        if (err != ESP_OK) {
            break;
        }
        ok = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000)) == ESP_OK;
        esp_netif_sntp_deinit();
    }

    if (ok) {
        time_t now = time(NULL);
        if (now > 1600000000 && svc_time_set_epoch(now)) {
            long long delta = (long long)now - (long long)rtc_before;
            s_last_sync = now;
            ESP_LOGI(TAG, "sntp: synced %lld UTC, rtc was %+lld s off", (long long)now, delta);
        } else {
            ESP_LOGW(TAG, "sntp: answered but rtc write failed");
        }
    } else {
        ESP_LOGW(TAG, "sntp: no answer in 12 s (%s)", esp_err_to_name(err == ESP_OK ? ESP_FAIL : err));
    }

    s_ntp_busy = false;
    vTaskDelete(NULL);
}

void svc_time_sync_ntp(void)
{
    if (s_ntp_busy) {
        return;
    }
    s_ntp_busy = true;
    if (xTaskCreate(ntp_task, "sntp", 4096, NULL, 3, NULL) != pdPASS) {
        s_ntp_busy = false;
        ESP_LOGW(TAG, "sntp: no task stack");
    }
}

bool svc_time_now(struct tm *out)
{
    struct tm utc;
    if (!out || !wd_rtc_read(&utc)) {
        return false;
    }
    time_t t = tm_to_epoch_utc(&utc);
    if (t <= 0) {
        return false;
    }
    t += (time_t)g_settings.tz_offset_min * 60;
    struct tm *lt = gmtime_r(&t, out);
    if (!lt) {
        return false;
    }
    s_valid = true;
    return true;
}

bool svc_time_set_local(const struct tm *local)
{
    struct tm utc = *local;
    time_t t = tm_to_epoch_utc(&utc);
    if (t <= 0) {
        return false;
    }
    t -= (time_t)g_settings.tz_offset_min * 60;
    struct tm *u = gmtime_r(&t, &utc);
    if (!u) {
        return false;
    }
    bool ok = wd_rtc_write(&utc);
    if (ok) {
        ESP_LOGI(TAG, "RTC set %04d-%02d-%02d %02d:%02d:%02d local",
                 local->tm_year + 1900, local->tm_mon + 1, local->tm_mday,
                 local->tm_hour, local->tm_min, local->tm_sec);
        s_valid = true;
    }
    return ok;
}
