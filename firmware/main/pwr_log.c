#include "pwr_log.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

#include "svc_ancs.h"
#include "svc_conn.h"
#include "watch_drivers.h"

/* A discharge trace only exists while the watch is off the cable, which is also
 * when there is no console - the samples have to be kept on the device and read
 * back later. One a minute for an hour and a half, in PSRAM, mirrored to NVS so a
 * brownout at the end of the run does not take the evidence with it. */

#define N        96
#define MAGIC    0x314c5257u   /* "WRL1" */
#define NVS_NS   "pwrl"
#define NVS_KEY  "ring"

typedef struct __attribute__((packed)) {
    uint32_t up_s;
    int16_t  pct;
    int16_t  mv;
    int16_t  ma;      /* negative = discharging */
    uint8_t  sec_on;  /* seconds the panel was lit during this minute */
    uint8_t  flags;
} prec_t;

enum {
    F_SCREEN_ON   = 1u << 0,
    F_WIFI_ON     = 1u << 1,   /* the switch is on, not necessarily associated */
    F_WIFI_CONN   = 1u << 2,
    F_BT_ON       = 1u << 3,
    F_BT_CONN     = 1u << 4,
    F_BT_ADV      = 1u << 5,
    F_ON_USB      = 1u << 6,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t head;    /* next write index */
    uint32_t count;   /* total samples ever taken, saturating */
    prec_t   s[N];
} ring_t;

static const char *TAG = "pwrlog";
static ring_t *s_ring;
static uint32_t s_last_min;
static uint32_t s_on_ticks;   /* 150 ms ticks with the panel lit */

static void flush_nvs(void)
{
    if (!s_ring) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_KEY, s_ring, sizeof(*s_ring));
    nvs_commit(h);
    nvs_close(h);
}

void pwr_log_init(void)
{
    if (s_ring) return;
    /* PSRAM on purpose: internal RAM is the scarce resource here and a 1.5 KB
     * .bss array once broke every recording on this board. */
    s_ring = heap_caps_calloc(1, sizeof(*s_ring), MALLOC_CAP_SPIRAM);
    if (!s_ring) {
        ESP_LOGW(TAG, "no PSRAM for the battery trace");
        return;
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(*s_ring);
        if (nvs_get_blob(h, NVS_KEY, s_ring, &len) == ESP_OK &&
            (len != sizeof(*s_ring) || s_ring->magic != MAGIC)) {
            memset(s_ring, 0, sizeof(*s_ring));
        }
        nvs_close(h);
    }
    s_ring->magic = MAGIC;
    ESP_LOGI(TAG, "battery trace ready, %u samples kept", (unsigned)s_ring->count);
}

void pwr_log_tick(bool screen_on)
{
    if (!s_ring) return;

    if (screen_on) s_on_ticks++;

    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
    uint32_t minute = now / 60;
    if (minute == s_last_min) return;
    s_last_min = minute;

    prec_t *r = &s_ring->s[s_ring->head];
    r->up_s = now;
    r->pct  = (int16_t)wd_pmu_battery_pct();
    r->mv   = (int16_t)wd_pmu_battery_mv();
    r->ma   = (int16_t)wd_pmu_batt_ma();
    r->sec_on = (uint8_t)(s_on_ticks * 150 / 1000 > 60 ? 60 : s_on_ticks * 150 / 1000);
    s_on_ticks = 0;
    r->flags = (uint8_t)((screen_on ? F_SCREEN_ON : 0) |
                         (wd_conn_wifi_enabled() ? F_WIFI_ON : 0) |
                         (wd_conn_wifi_connected() ? F_WIFI_CONN : 0) |
                         (wd_conn_bt_enabled() ? F_BT_ON : 0) |
                         (wd_ancs_connected() ? F_BT_CONN : 0) |
                         (wd_ancs_adv_active() ? F_BT_ADV : 0) |
                         (wd_pmu_vbus_in() ? F_ON_USB : 0));

    s_ring->head = (s_ring->head + 1) % N;
    if (s_ring->count < 0xffffffffu) s_ring->count++;

    if ((s_ring->count % 10) == 0) flush_nvs();
}

void pwr_log_dump(void)
{
    if (!s_ring || !s_ring->count) {
        printf("PWRLOG empty (init %s)\n", s_ring ? "ok" : "failed");
        return;
    }

    uint32_t n = s_ring->count < N ? s_ring->count : N;
    uint32_t start = (s_ring->head + N - n) % N;
    uint32_t oldest = s_ring->s[start].up_s;

    printf("PWRLOG %u samples, %us..%us uptime\n", (unsigned)n,
           (unsigned)oldest, (unsigned)s_ring->s[(s_ring->head + N - 1) % N].up_s);
    printf("  t_s  up_s  pct   mV    mA on_s wifi con bt btc adv usb\n");
    for (uint32_t i = 0; i < n; i++) {
        const prec_t *r = &s_ring->s[(start + i) % N];
        char macol[8];
        if (r->ma == -9999) {
            snprintf(macol, sizeof(macol), "%5s", "n/a");
        } else {
            snprintf(macol, sizeof(macol), "%5d", r->ma);
        }
        printf(" %5u %5u %4d %5d %s %4u    %c   %c  %c  %c   %c   %c   %c\n",
               (unsigned)(r->up_s - oldest), (unsigned)r->up_s, r->pct, r->mv, macol,
               (unsigned)r->sec_on,
               (r->flags & F_SCREEN_ON) ? 'Y' : '.',
               (r->flags & F_WIFI_ON)   ? 'Y' : '.',
               (r->flags & F_WIFI_CONN) ? 'Y' : '.',
               (r->flags & F_BT_ON)     ? 'Y' : '.',
               (r->flags & F_BT_CONN)   ? 'Y' : '.',
               (r->flags & F_BT_ADV)    ? 'Y' : '.',
               (r->flags & F_ON_USB)    ? 'Y' : '.');
    }
}

void pwr_log_clear(void)
{
    if (!s_ring) return;
    memset(s_ring, 0, sizeof(*s_ring));
    s_ring->magic = MAGIC;
    s_on_ticks = 0;
    flush_nvs();
    printf("PWRLOG cleared\n");
}
