#include <stdarg.h>
#include "pwr_log.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "nvs.h"

#include "svc_ancs.h"
#include "svc_conn.h"
#include "watch_drivers.h"

/* A discharge trace only exists while the watch is off the cable, which is also
 * when there is no console - the samples have to be kept on the device and read
 * back later.
 *
 * Every sample carries a boot id and a sequence number, because the run being
 * diagnosed starts with a reboot. Without them, samples from two boots interleave
 * (both start at uptime 60 s) and the trace reads as a sawtooth that is not there;
 * that is exactly what happened to the first wear run recorded here.
 *
 * 720 minutes is twelve hours, which covers an overnight run, and stays inside a
 * 24 KB NVS partition when mirrored. */

static const char *TAG = "pwrlog";

#define NVS_NS   "pwrl"
#define NVS_KEY  "ring"
#define NVS_BOOT "boot"

/* --- power A/B phase rig ---------------------------------------------------
 * One battery run is worth four when the firmware walks itself through
 * configurations. The rig only advances while VBUS is absent - charging samples
 * say nothing about discharge - rotates every N battery minutes, and stamps each
 * pwr.log line with the running phase so the summary fits them separately.
 *
 *   0 base          as shipped
 *   1 pm80          DFS ceiling 80 MHz instead of 240
 *   2 btoff         Bluetooth fully off (ANCS down)
 *   3 pm80+btoff    both, to see whether the two add
 *
 * Arm it with `phase <min>` and leave the watch unplugged; the charger restores
 * base and stops the rotation. */
static int      s_phase_min_per;      /* 0 = disarmed */
static int      s_phase_applied = -1;  /* last idx actually configured */
static uint32_t s_phase_batt_min;

static const char *phase_name(int i)
{
    static const char *names[4] = {"base", "pm80", "btoff", "pm80+btoff"};
    return names[i & 3];
}

static void phase_apply(int idx)
{
    if (idx == s_phase_applied) {
        return;
    }
    s_phase_applied = idx;
    bool pm80  = (idx == 1 || idx == 3);
    bool btoff = (idx == 2 || idx == 3);
    esp_pm_config_t cfg = {
        .max_freq_mhz = pm80 ? 80 : 240,
        .min_freq_mhz = 80,
        .light_sleep_enable = true,
    };
    esp_pm_configure(&cfg);
    wd_conn_bt_set_enabled(!btoff);
    ESP_LOGI(TAG, "power phase %d (%s)", idx, phase_name(idx));
}

void pwr_phase_arm(int min_per)
{
    s_phase_min_per = (min_per >= 5 && min_per <= 240) ? min_per : 0;
    s_phase_batt_min = 0;
    s_phase_applied = -1;   /* force a base apply on the next tick */
    /* Persist: the rig is armed from the bench and must survive whatever reboot
     * happens between arming and the next battery run. */
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "phase", (uint8_t)s_phase_min_per);
        nvs_commit(h);
        nvs_close(h);
    }
}

void pwr_phase_force(int idx)
{
    if (idx < 0 || idx > 3) {
        return;
    }
    s_phase_applied = -1;
    phase_apply(idx);
}

int pwr_phase_min_per(void) { return s_phase_min_per; }
int pwr_phase_idx(void)     { return s_phase_applied < 0 ? 0 : s_phase_applied; }

#define N        720
#define MAGIC    0x324c5257u   /* "WRL2" - bumped: the layout changed */

typedef struct __attribute__((packed)) {
    uint32_t seq;     /* monotonic per device; the only safe ordering key */
    uint32_t up_s;    /* seconds since this boot */
    uint32_t wall;    /* unix time, 0 if the clock was never set */
    uint16_t boot;    /* boot id, incremented in NVS at every init */
    int16_t  mv;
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
    uint32_t seq;     /* last sequence number written */
    prec_t   s[N];
} ring_t;

static ring_t   *s_ring;
static uint32_t s_last_min;
static uint32_t s_on_ticks;   /* 150 ms ticks with the panel lit */
static uint16_t s_boot;

static void flush_nvs(void)
{
    if (!s_ring) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_KEY, s_ring, sizeof(*s_ring));
    nvs_commit(h);
    nvs_close(h);
}

/* The phase rig is re-armed at boot from the same namespace: an armed rig that
 * forgets itself on a reboot turns the next battery run into a baseline-only run
 * that measures nothing new. */
static void phase_load(void)
{
    nvs_handle_t h;
    uint8_t m = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "phase", &m) == ESP_OK && m >= 5 && m <= 240) {
            s_phase_min_per = m;
        }
        nvs_close(h);
    }
}

/* The boot id lives outside the ring: it must survive a pwrlog clear, or two runs
 * separated by a clear become one indistinguishable block. */
static uint16_t next_boot_id(void)
{
    nvs_handle_t h;
    uint16_t id = 1;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return 0;
    }
    if (nvs_get_u16(h, NVS_BOOT, &id) != ESP_OK) {
        id = 0;
    }
    id++;
    nvs_set_u16(h, NVS_BOOT, id);
    nvs_commit(h);
    nvs_close(h);
    return id;
}

/* Append one line to a log on the card, keeping it bounded: when it passes rotate_at
 * it becomes <name>.1 and a fresh file starts, so a long run cannot fill the card and
 * the most recent run is always the readable one. */
static void sd_append_line(const char *path, long rotate_at, const char *fmt, ...)
{
    FILE *f = fopen(path, "a");
    if (!f) {
        return;
    }
    fseek(f, 0, SEEK_END);
    if (ftell(f) > rotate_at) {
        fclose(f);
        char old[64];
        snprintf(old, sizeof(old), "%s.1", path);
        remove(old);
        rename(path, old);
        f = fopen(path, "w");
        if (!f) {
            return;
        }
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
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
        if (nvs_get_blob(h, NVS_KEY, s_ring, &len) != ESP_OK ||
            len != sizeof(*s_ring) || s_ring->magic != MAGIC) {
            memset(s_ring, 0, sizeof(*s_ring));
        }
        nvs_close(h);
    }
    s_ring->magic = MAGIC;
    s_boot = next_boot_id();
    phase_load();
    if (s_phase_min_per) {
        ESP_LOGI(TAG, "power phase rig ARMED: %d battery min per phase",
                 s_phase_min_per);
    }
    ESP_LOGI(TAG, "battery trace ready: boot %u, %u samples kept",
             (unsigned)s_boot, (unsigned)s_ring->count);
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
    r->seq    = ++s_ring->seq;
    r->up_s   = now;
    r->wall   = (uint32_t)time(NULL);
    r->boot   = s_boot;
    r->mv     = (int16_t)wd_pmu_battery_mv();
    r->sec_on = (uint8_t)(s_on_ticks * 150 / 1000 > 60 ? 60 : s_on_ticks * 150 / 1000);
    s_on_ticks = 0;
    r->flags = (uint8_t)((screen_on ? F_SCREEN_ON : 0) |
                         (wd_conn_wifi_enabled() ? F_WIFI_ON : 0) |
                         (wd_conn_wifi_connected() ? F_WIFI_CONN : 0) |
                         (wd_conn_bt_enabled() ? F_BT_ON : 0) |
                         (wd_ancs_connected() ? F_BT_CONN : 0) |
                         (wd_ancs_adv_active() ? F_BT_ADV : 0) |
                         (wd_pmu_vbus_in() ? F_ON_USB : 0));

    if (s_phase_min_per) {
        if (wd_pmu_vbus_in()) {
            /* on the charger: hold base so the radio and clock come back, and
             * rewind so the next wear starts from phase 0 */
            s_phase_batt_min = 0;
            phase_apply(0);
        } else {
            phase_apply((int)((s_phase_batt_min / s_phase_min_per) & 3));
            s_phase_batt_min++;
        }
    }

    s_ring->head = (s_ring->head + 1) % N;
    if (s_ring->count < 0xffffffffu) s_ring->count++;

    if ((s_ring->count % 10) == 0) flush_nvs();

    /* The ring is in PSRAM and its NVS copy is only written every ten minutes, so a
     * wear run that ended at the charger - the one place a reset always happens - lost
     * its samples before anyone could read them. Keep a line per minute on the card:
     * it survives the plug-in, and it is readable by `cat pwr.log` with no second
     * session to lose. */
    char tail[16] = "";
    if (s_phase_min_per) {
        snprintf(tail, sizeof(tail), " ph=%d", pwr_phase_idx());
    }
    sd_append_line("/sdcard/pwr.log", 262144,
                   "%u boot=%u up=%u mv=%d on=%u wifi=%u bt=%u adv=%u usb=%u%s\n",
                   (unsigned)r->wall, (unsigned)r->boot, (unsigned)r->up_s,
                   (int)r->mv, (unsigned)r->sec_on,
                   (unsigned)(wd_conn_wifi_connected() ? 1 : 0),
                   (unsigned)(wd_ancs_connected() ? 1 : 0),
                   (unsigned)(wd_ancs_adv_active() ? 1 : 0),
                   (unsigned)(wd_pmu_vbus_in() ? 1 : 0), tail);
}

/* Slope in mV per hour over the battery-only samples of one boot, plus the state
 * they were recorded in. This is the number the plan is judged on, so it is printed
 * rather than left for whoever reads the table. */
static void print_run(const prec_t *first, const prec_t *last, uint32_t n_batt,
                      uint32_t secs, const char *states)
{
    if (n_batt < 5 || secs == 0) {
        return;
    }
    int dmv = (int)last->mv - (int)first->mv;
    printf("  run boot %u: %u min on battery, %d mV (%d mV/h), %s\n",
           (unsigned)first->boot, (unsigned)(secs / 60), dmv,
           (int)((int64_t)dmv * 3600 / (int64_t)secs), states);
}

void pwr_log_dump(void)
{
    if (!s_ring || !s_ring->count) {
        printf("PWRLOG empty (init %s)\n", s_ring ? "ok" : "failed");
        return;
    }

    uint32_t n = s_ring->count < N ? s_ring->count : N;
    uint32_t start = (s_ring->head + N - n) % N;

    printf("PWRLOG %u samples, boot %u, %u total\n", (unsigned)n,
           (unsigned)s_boot, (unsigned)s_ring->count);
    printf("  seq boot  up_s      wall  mV on_s scr wifi bt adv usb\n");

    /* Collect the longest battery-only stretch per boot so the summary is about
     * the state the plan targets, not a run that was on the charger. */
    const prec_t *run_first = NULL, *run_last = NULL;
    uint32_t run_secs = 0, run_n = 0;
    char run_states[40] = "";
    bool run_dark = true, run_bt = false, run_wifi = false;

    for (uint32_t i = 0; i < n; i++) {
        const prec_t *r = &s_ring->s[(start + i) % N];
        if (r->seq == 0) {
            continue;
        }
        printf(" %5u %4u %5u %9u %4d %4u   %c   %c   %c   %c   %c\n",
               (unsigned)r->seq, (unsigned)r->boot, (unsigned)r->up_s,
               (unsigned)r->wall, r->mv, (unsigned)r->sec_on,
               (r->flags & F_SCREEN_ON) ? 'Y' : '.',
               (r->flags & F_WIFI_ON)   ? 'Y' : '.',
               (r->flags & F_BT_ON)     ? 'Y' : '.',
               (r->flags & F_BT_ADV)    ? 'Y' : '.',
               (r->flags & F_ON_USB)    ? 'Y' : '.');

        bool on_batt = !(r->flags & F_ON_USB);
        if (on_batt) {
            if (!run_first) {
                run_first = r;
                run_secs = 0;
                run_n = 0;
                run_dark = true;
                run_bt = run_wifi = false;
            }
            run_last = r;
            run_n++;
            run_secs += 60;
            if (r->sec_on > 5) run_dark = false;
            run_bt |= (r->flags & F_BT_ON) != 0;
            run_wifi |= (r->flags & F_WIFI_ON) != 0;
        } else if (run_first) {
            /* charger came on: report this stretch if it is the longest so far */
            if (run_n >= 5) {
                snprintf(run_states, sizeof(run_states), "%s%s%s",
                         run_dark ? "screen off" : "screen used",
                         run_bt ? ", bt on" : "", run_wifi ? ", wifi on" : "");
                print_run(run_first, run_last, run_n, run_secs, run_states);
            }
            run_first = NULL;
        }
    }
    if (run_first) {
        snprintf(run_states, sizeof(run_states), "%s%s%s",
                 run_dark ? "screen off" : "screen used",
                 run_bt ? ", bt on" : "", run_wifi ? ", wifi on" : "");
        print_run(run_first, run_last, run_n, run_secs, run_states);
    }
}

void pwr_log_clear(void)
{
    if (!s_ring) return;
    memset(s_ring, 0, sizeof(*s_ring));
    s_ring->magic = MAGIC;
    s_on_ticks = 0;
    s_last_min = 0;
    flush_nvs();
    printf("PWRLOG cleared (boot %u continues)\n", (unsigned)s_boot);
}

/* Summarise /sdcard/pwr.log on the device. A day of samples is ~150 KB and the console
 * manages about two lines a second, so dumping it takes a quarter of an hour and gets
 * cut off halfway - which is how a full day's wear came back as nothing.
 *
 * The slope is a least-squares fit over every battery sample of the boot, not the first
 * against the last: the gauge quantises to 1 mV and jumps when a notification arrives, so
 * two single samples at the ends of an hour put a 20% error on the number that decides
 * the whole power budget. The observed range is printed beside it for the same reason -
 * a fit inside a 3 mV band is not a discharge curve. */
void pwr_log_summary(void)
{
    FILE *f = fopen("/sdcard/pwr.log", "r");
    if (!f) {
        printf("PWRSUM: no /sdcard/pwr.log\n");
        return;
    }
    char line[128];
    int lines = 0, cur_boot = -1, boots = 0;
    uint32_t first_wall = 0, last_wall = 0;

    /* per boot */
    uint32_t t0 = 0;                  /* wall of this boot's first battery sample */
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    int lo = 0, hi = 0;
    uint32_t on_s = 0, bt_min = 0, adv_min = 0, wifi_min = 0, usb_min = 0;
    int cur_ph = -1;
    static const char *ph_names[4] = {"base", "pm80", "btoff", "pm80+btoff"};
    char ph_label[24] = "";   /* label of the group being flushed */

#define FLUSH_BOOT()                                                                   \
    do {                                                                               \
        if (cur_boot >= 0 && n >= 5) {                                                 \
            double den = n * sxx - sx * sx;                                            \
            double slope = den > 0.0 ? (n * sxy - sx * sy) / den : 0.0;                \
            printf("  boot %d%s: %d min batt, %d mV/h fit (%d..%d mV, spread %d) "       \
                   "on=%us bt=%umin adv=%umin wifi=%umin usb=%umin\n",                 \
                   cur_boot, ph_label, (int)((last_wall - t0) / 60), (int)(slope * 60.0), lo,   \
                   hi, hi - lo, (unsigned)on_s, (unsigned)bt_min, (unsigned)adv_min,   \
                   (unsigned)wifi_min, (unsigned)usb_min);                             \
        } else if (cur_boot >= 0) {                                                    \
            printf("  boot %d: too few battery samples (%d)\n", cur_boot, (int)n);      \
        }                                                                              \
        n = sx = sy = sxx = sxy = 0;                                                   \
        lo = hi = 0;                                                                   \
        on_s = bt_min = adv_min = wifi_min = usb_min = 0;                              \
        t0 = 0;                                                                        \
    } while (0)

    while (fgets(line, sizeof(line), f)) {
        int wall = 0, boot = 0, up = 0, mv = 0, on = 0, wifi = 0, bt = 0, adv = 0, usb = 0;
        if (sscanf(line, "%d boot=%d up=%d mv=%d on=%d wifi=%d bt=%d adv=%d usb=%d",
                   &wall, &boot, &up, &mv, &on, &wifi, &bt, &adv, &usb) != 9) {
            continue;
        }
        lines++;
        if (!first_wall) {
            first_wall = wall;
        }
        int ph = -1;   /* lines without a phase tag predate the rig */
        for (const char *p = line; (p = strstr(p, " ph=")) != NULL; p += 1) {
            ph = atoi(p + 4);
        }
        if (boot != cur_boot || ph != cur_ph) {
            FLUSH_BOOT();
            cur_boot = boot;
            cur_ph = ph;
            boots++;
            ph_label[0] = 0;
            if (ph >= 0 && ph < 4) {
                snprintf(ph_label, sizeof(ph_label), " ph=%d(%s)", ph, ph_names[ph]);
            }
        }
        last_wall = wall;
        on_s += (uint32_t)on;
        if (usb) {
            usb_min++;
            continue;   /* charging samples say nothing about discharge */
        }
        if (!t0) {
            t0 = wall;
            lo = hi = mv;
        }
        if (mv < lo) lo = mv;
        if (mv > hi) hi = mv;
        double x = (double)(wall - t0) / 60.0;
        n += 1.0;
        sx += x;
        sy += mv;
        sxx += x * x;
        sxy += x * ((double)mv);
        if (bt) bt_min++;
        if (adv) adv_min++;
        if (wifi) wifi_min++;
    }
    FLUSH_BOOT();
    fclose(f);
    printf("PWRSUM: %d lines, %d boots, %u min span\n", lines, boots,
           (unsigned)((last_wall - first_wall) / 60));
#undef FLUSH_BOOT
}
