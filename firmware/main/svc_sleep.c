#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "svc_sleep.h"
#include "svc_time.h"

static const char *TAG = "sleep";
static const char *NVS_NS = "sleep";
static const char *NVS_KEY = "night";

/* Cole-Kripke, one-minute epochs (Cole RJ et al. 1992, Sleep 15:461-469). The
 * seven weights span four epochs back to two forward; D < 1 scores sleep. */
static const int W_P4 = 106, W_P3 = 54, W_P2 = 58, W_P1 = 76, W_C = 230,
                 W_N1 = 74, W_N2 = 67;

/* Activity counts, in the arbitrary units actigraphy uses, calibrated to this
 * sensor instead of assumed. Cole's threshold is only meaningful in HIS counts,
 * so a fixed milli-g scale cannot work: on the bench this accelerometer reports a
 * mean |deviation| near 28 mg while the watch lies still on a desk, which any
 * fixed floor would score as "awake" all night.
 *
 * Instead the per-minute mean is normalised against the wearer's own range: the
 * 10th percentile of the last 24 hours is "still", the 90th is "moving", and
 * counts put still at 0 and moving at the 300 cap. A tight strap, a loose one, a
 * different wrist - all shift both ends together, which is the point. */
#define PCT_STILL 10
#define PCT_MOVE  90
#define COLD_STILL_MG 12
#define COLD_MOVE_MG  180

#define EPOCH_SEC      60
#define OPEN_AFTER     3    /* consecutive sleep epochs before a night starts */
#define CLOSE_AFTER    10   /* consecutive wake epochs that end it */
#define MIN_ASLEEP_MIN 60   /* a nap shorter than this is not a night */

typedef struct {
    uint32_t magic;
    sleep_night_t n;
    uint8_t  nseg;
    uint8_t  seg[SLEEP_SEGS];
} night_blob_t;

#define BLOB_MAGIC 0x534C5031u

static uint8_t  *s_min;        /* PSRAM: 1440 minute-of-day states */
static uint16_t *s_mean;       /* PSRAM: 1440 minute-of-day mean deviation, mg */
static int32_t  s_min_date;    /* YYYYMMDD s_min belongs to */
static int      s_still = COLD_STILL_MG;
static int      s_move  = COLD_MOVE_MG;

static int      s_cnt[7];      /* ring of closed-epoch activity counts */
static int      s_cnt_n;       /* epochs closed since boot */

static uint32_t s_sec_sum, s_sec_n;
static uint32_t s_epoch_sum, s_epoch_n;
static int      s_epoch_sec;
static int64_t  s_last_poll_us;

static bool     s_open;
static bool     s_in_sleep;
static int      s_start_min;   /* minute of day the night started */
static int      s_date;        /* date the night started */
static uint16_t s_asleep, s_wake;
static uint8_t  s_awk;
static int      s_sleep_streak, s_wake_streak;

static night_blob_t s_last;
static bool     s_have_last;

static uint8_t *mins(void)
{
    if (!s_min) {
        s_min = heap_caps_malloc(1440, MALLOC_CAP_SPIRAM);
        if (s_min) {
            memset(s_min, 0, 1440);
        }
    }
    return s_min;
}

static uint16_t *means(void)
{
    if (!s_mean) {
        s_mean = heap_caps_malloc(1440 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (s_mean) {
            memset(s_mean, 0, 1440 * sizeof(uint16_t));
        }
    }
    return s_mean;
}

/* Percentiles of the last 24 h of per-minute means, by histogram: 1440 samples in
 * 256 bins costs nothing once a minute, and it keeps the calibration in step with
 * the wearer instead of with a bench measurement. */
static void recalibrate(void)
{
    uint16_t *m = means();
    if (!m) {
        return;
    }
    int hist[256];
    memset(hist, 0, sizeof(hist));
    int n = 0;
    for (int i = 0; i < 1440; i++) {
        if (m[i] == 0) {
            continue;
        }
        int b = m[i] >> 2;          /* 4 mg per bin, 0..1020 */
        if (b > 255) {
            b = 255;
        }
        hist[b]++;
        n++;
    }
    if (n < 60) {                   /* not enough history: keep the defaults */
        return;
    }
    int want_lo = n * PCT_STILL / 100, want_hi = n * PCT_MOVE / 100;
    int acc = 0, lo = COLD_STILL_MG, hi = COLD_MOVE_MG;
    for (int b = 0; b < 256; b++) {
        acc += hist[b];
        if (acc <= want_lo) {
            lo = b * 4;
        }
        if (acc < want_hi) {
            hi = b * 4;
        }
    }
    if (hi - lo < 20) {
        hi = lo + 20;               /* a flat day still needs a usable range */
    }
    s_still = lo;
    s_move = hi;
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    night_blob_t b;
    size_t len = sizeof(b);
    if (nvs_get_blob(h, NVS_KEY, &b, &len) == ESP_OK && len == sizeof(b) &&
        b.magic == BLOB_MAGIC) {
        s_last = b;
        s_have_last = true;
    }
    nvs_close(h);
}

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    s_last.magic = BLOB_MAGIC;
    if (nvs_set_blob(h, NVS_KEY, &s_last, sizeof(s_last)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

static int local_minute(int *date_out)
{
    struct tm tm;
    if (!svc_time_now(&tm)) {
        if (date_out) {
            *date_out = 0;
        }
        return -1;
    }
    if (date_out) {
        *date_out = (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
    }
    return tm.tm_hour * 60 + tm.tm_min;
}

/* Epoch `abs_i` counts, or 0 once it has fallen out of the ring. */
static int cnt_at(int abs_i)
{
    if (abs_i < 0 || abs_i >= s_cnt_n || abs_i <= s_cnt_n - 8) {
        return 0;
    }
    return s_cnt[abs_i % 7];
}

/* Cole-Kripke for epoch abs_i. Missing neighbours (the first and last two
 * epochs) contribute nothing, which biases those few epochs toward sleep - they
 * never decide a night on their own. */
static bool ck_sleep(int abs_i)
{
    long s = (long)W_P4 * cnt_at(abs_i - 4) + (long)W_P3 * cnt_at(abs_i - 3) +
             (long)W_P2 * cnt_at(abs_i - 2) + (long)W_P1 * cnt_at(abs_i - 1) +
             (long)W_C * cnt_at(abs_i) + (long)W_N1 * cnt_at(abs_i + 1) +
             (long)W_N2 * cnt_at(abs_i + 2);
    return (double)s * 0.001 < 1.0;
}

static void set_minute(int minute, bool sleep)
{
    uint8_t *m = mins();
    if (m && minute >= 0) {
        m[minute % 1440] = sleep ? 1 : 2;
    }
}

static void finalize(void)
{
    s_open = false;
    s_in_sleep = false;
    s_sleep_streak = s_wake_streak = 0;
    if (s_asleep < MIN_ASLEEP_MIN) {
        ESP_LOGI(TAG, "session discarded: %u min asleep", (unsigned)s_asleep);
        s_asleep = s_wake = 0;
        s_awk = 0;
        return;
    }
    if (s_have_last && s_last.n.date == s_date && s_last.n.asleep_m >= s_asleep) {
        ESP_LOGI(TAG, "session %u min is not better than the stored %u min",
                 (unsigned)s_asleep, (unsigned)s_last.n.asleep_m);
        s_asleep = s_wake = 0;
        s_awk = 0;
        return;
    }

    uint8_t *m = mins();
    int span = s_asleep + s_wake;

    /* Webster rescoring (Webster 1982): an isolated wake inside a stable sleep
     * stretch is a movement, not an awakening, and an isolated sleep epoch inside
     * a long wake stretch is a quiet wake. Applied to the ROLLING copy so the
     * stored per-minute states match the numbers on the screen. */
    if (m) {
        for (int i = 4; i < span - 4; i++) {
            int idx = (s_start_min + i) % 1440;
            if (m[idx] != 2) {
                continue;
            }
            int sleep_around = 0;
            for (int j = -4; j <= 4; j++) {
                if (j && (s_start_min + i + j) >= 0 &&
                    m[(s_start_min + i + j) % 1440] == 1) {
                    sleep_around++;
                }
            }
            if (sleep_around >= 7) {
                m[idx] = 1;
            }
        }
    }

    /* Recompute from the rescored minutes: a morning glance should add up. */
    uint16_t asleep = 0, waso = 0;
    uint8_t awk = 0;
    bool in_sleep = false;
    int wake_run = 0;
    for (int i = 0; i < span; i++) {
        int idx = (s_start_min + i) % 1440;
        bool slp = !m || m[idx] != 2;
        if (slp) {
            asleep++;
            in_sleep = true;
            wake_run = 0;
        } else {
            waso++;
            wake_run++;
            if (wake_run == 2) {
                awk++;      /* two minutes of movement is an awakening */
            }
            in_sleep = false;
        }
    }

    s_last.n.date = s_date;
    s_last.n.bed_m = (uint16_t)(s_start_min % 1440);
    s_last.n.wake_m = (uint16_t)((s_start_min + span) % 1440);
    s_last.n.asleep_m = asleep;
    s_last.n.waso_m = waso;
    s_last.n.awakenings = awk;
    s_last.n.eff_pct = (uint8_t)((100u * asleep) / (span > 0 ? span : 1));
    s_last.nseg = 0;

    /* 5-minute slots for the app: 96 slots is 8 hours, the longest night worth
     * drawing, and each slot takes the majority of its own minutes. */
    for (int s = 0; s < SLEEP_SEGS && s * 5 < span; s++) {
        int slp = 0, tot = 0;
        for (int k = 0; k < 5; k++) {
            int i = s * 5 + k;
            if (i >= span) {
                break;
            }
            int idx = (s_start_min + i) % 1440;
            tot++;
            if (!m || m[idx] != 2) {
                slp++;
            }
        }
        s_last.seg[s] = (tot && slp * 2 >= tot) ? 1 : 2;
        s_last.nseg++;
    }
    s_have_last = true;
    save();
    ESP_LOGI(TAG, "night %ld: %u min asleep, %u min awake, %u wakes, %u%%",
             (long)s_last.n.date, (unsigned)asleep, (unsigned)waso,
             (unsigned)awk, (unsigned)s_last.n.eff_pct);

    s_asleep = s_wake = 0;
    s_awk = 0;
}

/* One closed 60 s epoch: counts, score the epoch two back (its lookahead now
 * exists), and run the session state machine. */
static int normalize(int mean)
{
    int span = s_move - s_still;
    if (span < 1) {
        span = 1;
    }
    int c = (300 * (mean - s_still)) / span;
    if (c < 0) {
        c = 0;
    }
    if (c > 300) {
        c = 300;
    }
    return c;
}

static void close_epoch(void)
{
    int mean = s_epoch_n ? (int)(s_epoch_sum / s_epoch_n) : 0;
    s_epoch_sum = s_epoch_n = 0;
    s_epoch_sec = 0;

    int date = 0;
    int now_min = local_minute(&date);
    if (date && date != s_min_date) {
        /* a new day resets the picture; the night in progress keeps its counters */
        if (mins()) {
            memset(s_min, 0, 1440);
        }
        if (means()) {
            memset(s_mean, 0, 1440 * sizeof(uint16_t));
        }
        s_min_date = date;
    }
    if (now_min >= 0 && means()) {
        s_mean[now_min % 1440] = (uint16_t)mean;
    }
    recalibrate();

    int counts = normalize(mean);
    s_cnt[s_cnt_n % 7] = counts;
    s_cnt_n++;

    int scored = s_cnt_n - 3;
    if (scored < 0) {
        return;
    }
    bool sleep = ck_sleep(scored);
    /* the scored epoch is two minutes behind the clock */
    if (now_min >= 0) {
        set_minute(now_min - 2, sleep);
    }

    if (sleep) {
        s_sleep_streak++;
        s_wake_streak = 0;
    } else {
        s_wake_streak++;
        s_sleep_streak = 0;
    }

    if (!s_open && s_sleep_streak >= OPEN_AFTER) {
        s_open = true;
        s_in_sleep = true;
        s_start_min = now_min >= 0 ? (now_min - 2 - s_sleep_streak) : 0;
        if (s_start_min < 0) {
            s_start_min += 1440;
        }
        s_date = date;
        s_asleep = (uint16_t)s_sleep_streak;
        s_wake = 0;
        s_awk = 0;
        ESP_LOGI(TAG, "night opened at %02d:%02d", s_start_min / 60, s_start_min % 60);
        return;
    }

    if (!s_open) {
        return;
    }
    if (sleep) {
        s_asleep++;
        if (!s_in_sleep && s_wake >= 2) {
            s_awk++;
        }
        s_in_sleep = true;
    } else {
        s_wake++;
        s_in_sleep = false;
    }
    if (s_wake_streak >= CLOSE_AFTER) {
        finalize();
    }
}

void svc_sleep_start(void)
{
    mins();
    load();
    s_last_poll_us = esp_timer_get_time();
    ESP_LOGI(TAG, "tracking starts (stored night %s)", s_have_last ? "present" : "none");
}

void svc_sleep_feed(int16_t delta_mg)
{
    int d = delta_mg < 0 ? -delta_mg : delta_mg;
    if (d > 2000) {
        d = 2000;   /* a knock is one sample, not an epoch */
    }
    s_sec_sum += (uint32_t)d;
    s_sec_n++;
}

void svc_sleep_poll(void)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_poll_us < 1000000) {
        return;
    }
    s_last_poll_us = now;

    uint32_t n = s_sec_n;
    uint32_t mean = n ? (s_sec_sum / n) : 0;
    s_sec_sum = s_sec_n = 0;
    s_epoch_sum += mean;
    s_epoch_n++;
    s_epoch_sec++;
    if (s_epoch_sec >= EPOCH_SEC) {
        close_epoch();
    }
}

bool svc_sleep_last(sleep_night_t *out)
{
    if (!s_have_last || !out) {
        return false;
    }
    *out = s_last.n;
    return true;
}

int svc_sleep_segments(uint8_t *out, int max)
{
    if (!s_have_last || !out) {
        return 0;
    }
    int n = s_last.nseg < max ? s_last.nseg : max;
    memcpy(out, s_last.seg, (size_t)n);
    return n;
}

void svc_sleep_status(char *buf, int len)
{
    int mean = s_epoch_n ? (int)(s_epoch_sum / s_epoch_n) : 0;
    snprintf(buf, len,
             "epoch %d/%d mean=%dmg counts=%d still=%d move=%d open=%d asleep=%u "
             "wake=%u streak=%d/%d last=%s",
             s_epoch_sec, EPOCH_SEC, mean, normalize(mean), s_still, s_move,
             (int)s_open, (unsigned)s_asleep, (unsigned)s_wake, s_sleep_streak,
             s_wake_streak, s_have_last ? "yes" : "no");
}

void svc_sleep_clear(void)
{
    s_have_last = false;
    memset(&s_last, 0, sizeof(s_last));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, NVS_KEY);
        nvs_commit(h);
        nvs_close(h);
    }
    s_open = false;
    s_asleep = s_wake = 0;
    s_awk = 0;
    s_sleep_streak = s_wake_streak = 0;
    if (mins()) {
        memset(s_min, 0, 1440);
    }
    if (means()) {
        memset(s_mean, 0, 1440 * sizeof(uint16_t));
    }
    s_still = COLD_STILL_MG;
    s_move = COLD_MOVE_MG;
    ESP_LOGI(TAG, "cleared");
}

/* A synthetic night so the app can be seen before morning: 8 h asleep with three
 * two-minute awakenings, onset at 22:40. */
void svc_sleep_sim(void)
{
    memset(&s_last, 0, sizeof(s_last));
    s_last.n.date = 20261211;
    s_last.n.bed_m = 22 * 60 + 40;
    s_last.n.asleep_m = 8 * 60 - 6;
    s_last.n.waso_m = 6;
    s_last.n.awakenings = 3;
    s_last.n.eff_pct = 99;
    s_last.n.wake_m = (uint16_t)((s_last.n.bed_m + 480) % 1440);
    int slots = SLEEP_SEGS;
    for (int i = 0; i < slots; i++) {
        s_last.seg[i] = 1;
    }
    s_last.seg[6] = 2;
    s_last.seg[30] = 2;
    s_last.seg[61] = 2;
    s_last.nseg = (uint8_t)slots;
    s_have_last = true;
    save();
    ESP_LOGI(TAG, "simulated night stored");
}
