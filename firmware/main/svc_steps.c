#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "settings.h"
#include "svc_steps.h"
#include "svc_sleep.h"
#include "svc_time.h"
#include "watch_drivers.h"

extern volatile bool g_screen_on;

static const char *TAG = "steps";
static const char *NVS_NS = "steps";

/* Walking at ~2 Hz puts a 300-900 mg spike on the gravity vector once per step.
 * Detect a rising crossing, then require the signal to fall back below a lower
 * threshold before the next step can count - that is what makes it immune to
 * standing sway, and the 300 ms refractory ceiling is 200 steps/min. */
/* Over-counting came from counting every isolated jolt: a hand gesture or a tap on
 * the desk clears 260 mg and looks exactly like one step. Real walking is a rhythm,
 * so a candidate only counts when it follows a plausible cadence - and the very
 * first steps of a walk are allowed through while that rhythm is still forming. */
#define STEP_RISE_MG     330    /* from rest: only a solid step gets you going */
#define STEP_RISE_WALK_MG 240   /* once a rhythm exists, weak steps count too */
/* Measured on a test wrist 2026-12-10 (108 excursions, 25 real steps): the noise
 * cluster tops out near 190 mg and real steps land 234-720 mg, so 240 is the
 * pass that separates them. 330 was losing the 234-306 band - 3 of 25 steps. */
#define STEP_FALL_MG     140
#define STEP_MAX_MG      1800    /* a drop or a knock is not a step */
#define STEP_REFRACTORY_MS 300
/* Fitted to a real 25-step walk (trace in calib/walk6.raw): the walk itself steps
 * every 0.55-0.70 s, while handling the watch off the wrist produces bursts at
 * 0.15-0.35 s and 1.5-3 s. A 0.35-1.2 s band counted that walk at 26 for 25 and
 * cut the off-wrist noise by two thirds. */
#define STEP_MIN_INTERVAL_US (350 * 1000LL)    /* faster than 2.9 steps/s is not a step */
#define STEP_MAX_INTERVAL_US (1200 * 1000LL)   /* slower than 0.83 steps/s is not a walk */
#define STEP_START_ALLOWANCE 3                 /* free steps before rhythm is required */
#define STEP_DBG_GATE_MG 100                   /* log every excursion worth seeing */
#define STEP_EV_MAX 512                        /* ~3 KB of excursions, kept in RAM */
#define STEPS_HISTORY    7                /* days kept for the week view */

static uint32_t s_count;          /* steps today */
static uint32_t s_persisted;
static int32_t  s_day;            /* YYYYMMDD the count belongs to */
static int16_t  s_peak;           /* highest deviation since the last trough */
static bool     s_dbg;            /* record every excursion, for tuning */
/* Recorded on the watch rather than streamed: a walk has to happen away from the
 * cable, so the trace waits in RAM until the watch is plugged back in and dumped. */
typedef struct {
    int16_t  peak;
    uint32_t at_ms;      /* absolute, so a recording can be replayed offline exactly */
    char     r;
} step_ev_t;
/* PSRAM, allocated only while recording. In .bss this 4 KB came out of internal RAM
 * and the I2S DMA pool is internal-only: with it resident the audio channel could not
 * allocate a descriptor ("i2s_alloc_dma_desc: allocate DMA buffer failed") and every
 * recording start failed. PSRAM is 8 MB and unreachable by DMA, which makes it exactly
 * the right place for a diagnostic buffer. */
static step_ev_t *s_ev;
static int  s_ev_n;
static int  s_ev_head;
static int  s_ev_dropped;
/* A lone jolt is not a walk. The first step of a burst is held back and only
 * credited once a second step arrives inside the cadence window - unclipping the
 * charger, tapping the desk or gesturing all stop counting at exactly this point.
 * The 2026-12-10 trace had 7 such jolts inside a "25 step" walk, and 249 steps
 * accumulated at a desk the same day. */
static bool    s_pending;
static int64_t s_pending_us;
static int64_t  s_last_step_us;
static int64_t  s_prev_step_us;   /* the one before it: cadence needs two */
static int64_t  s_last_candidate_us;  /* last jolt that met the thresholds */
static int      s_run;                /* steps since the last quiet gap */
static int16_t  s_delta_mg;       /* live deviation from the gravity baseline */
static bool     s_ready;

static int32_t today_key(void)
{
    struct tm now;
    if (!svc_time_now(&now)) {
        return -1;
    }
    return (now.tm_year + 1900) * 10000 + (now.tm_mon + 1) * 100 + now.tm_mday;
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    int32_t day = 0;
    uint32_t n = 0;
    nvs_get_i32(h, "day", &day);
    nvs_get_u32(h, "n", &n);
    nvs_close(h);
    s_day = day;
    s_count = n;
    s_persisted = n;
}

static void save(bool force)
{
    if (!force && s_count == s_persisted) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_i32(h, "day", s_day);
    nvs_set_u32(h, "n", s_count);
    if (nvs_commit(h) == ESP_OK) {
        s_persisted = s_count;
    }
    nvs_close(h);
}

/* Midnight rolls the count over; a clock that jumps backwards (timezone change,
 * RTC set after boot) starts a fresh day rather than merging two days. */
/* Seven day totals, newest last. Stored as one blob so a write is atomic and the
 * week survives a reboot, which is the whole point of keeping it. */
typedef struct {
    int32_t day[STEPS_HISTORY];
    uint32_t count[STEPS_HISTORY];
} steps_hist_t;

static steps_hist_t s_hist;
static bool s_hist_loaded;
int svc_steps_history(uint32_t *out, int max);

static void hist_load(void)
{
    if (s_hist_loaded) {
        return;
    }
    s_hist_loaded = true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t len = sizeof(s_hist);
    if (nvs_get_blob(h, "hist", &s_hist, &len) != ESP_OK || len != sizeof(s_hist)) {
        memset(&s_hist, 0, sizeof(s_hist));
    }
    nvs_close(h);
}

static void hist_push(int32_t day, uint32_t count)
{
    hist_load();
    if (day == 0) {
        return;
    }
    for (int i = 0; i < STEPS_HISTORY; i++) {
        if (s_hist.day[i] == day) {      /* already recorded: update in place */
            s_hist.count[i] = count;
            return;
        }
    }
    for (int i = 0; i < STEPS_HISTORY - 1; i++) {
        s_hist.day[i] = s_hist.day[i + 1];
        s_hist.count[i] = s_hist.count[i + 1];
    }
    s_hist.day[STEPS_HISTORY - 1] = day;
    s_hist.count[STEPS_HISTORY - 1] = count;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "hist", &s_hist, sizeof(s_hist));
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Oldest first, today last; a day with no data reads as zero. */
int svc_steps_history(uint32_t *out, int max)
{
    hist_load();
    if (!out || max <= 0) {
        return 0;
    }
    int n = STEPS_HISTORY < max ? STEPS_HISTORY : max;
    for (int i = 0; i < n; i++) {
        out[i] = s_hist.count[STEPS_HISTORY - n + i];
    }
    if (n > 0) {
        out[n - 1] = svc_steps_today();   /* today is live, not the stored copy */
    }
    return n;
}

static void check_day(void)
{
    int32_t k = today_key();
    if (k < 0) {
        return;
    }
    if (s_day != k) {
        hist_push(s_day, s_count);       /* keep yesterday before clearing it */
        s_run = 0;
        if (s_day != 0) {
            ESP_LOGI(TAG, "new day %ld, previous %ld had %u steps",
                     (long)k, (long)s_day, (unsigned)s_count);
        }
        s_day = k;
        s_count = 0;
        s_persisted = 0;
        save(true);
    }
}

/* One sample of the gravity deviation. The task feeds real accelerometer data; the
 * console feeds a synthetic waveform so the thresholds are testable without walking. */
/* One verdict per excursion, 'A' accept and R/S/C/X the reason it did not count:
 * R refractory, S below the rise threshold, C cadence outside the walking band,
 * X above the knock ceiling. The peak is the value the excursion reached between
 * two troughs, not the sample that happened to cross the line - a step is a shape,
 * not a point. */
static void verdict(int16_t peak, int64_t now_us)
{
    /* Measure from the nearest preceding candidate, not the last counted step:
     * with a held step in hand the cadence must be judged against that, or a
     * walk that starts slowly rejects its own steps as "cadence out of band". */
    int64_t ref_us = s_pending ? s_pending_us : s_last_step_us;
    int64_t gap_us = ref_us ? (now_us - ref_us) : 0;
    char r = 0;
    int16_t rise = (s_run >= STEP_START_ALLOWANCE) ? STEP_RISE_WALK_MG : STEP_RISE_MG;
    if (peak > STEP_MAX_MG) {
        r = 'X';
    } else if (peak < rise) {
        r = 'S';
    } else if (s_last_step_us && gap_us < STEP_REFRACTORY_MS * 1000) {
        /* A bounce this close is the same step twice. Drop the held step as well:
         * leaving it in place let the NEXT candidate credit it a second time, which
         * is how a 25 step walk read 30 on 2026-12-10. Conservative on purpose -
         * an occasional step is lost rather than a phantom counted. */
        s_pending = false;
        r = 'R';
    } else if (s_run >= STEP_START_ALLOWANCE &&
               (gap_us < STEP_MIN_INTERVAL_US || gap_us > STEP_MAX_INTERVAL_US)) {
        r = 'C';
    }
    if (!r && !s_pending) {
        s_pending = true;          /* hold it: one jolt on its own counts for nothing */
        s_pending_us = now_us;
        r = 'P';
    } else if (!r) {
        uint32_t credit = 1;
        int64_t pgap = now_us - s_pending_us;    /* gap to the held step, not to the last counted one */
        if (pgap >= STEP_MIN_INTERVAL_US && pgap <= STEP_MAX_INTERVAL_US) {
            credit = 2;            /* the held step is real after all */
            s_run = 2;
        } else {
            s_pending_us = now_us; /* too late to be a cadence: replace it */
            r = 'P';
        }
        if (r != 'P') {
            s_pending = false;
            r = 'A';
            s_prev_step_us = s_last_step_us;
            s_last_step_us = now_us;
            s_last_candidate_us = now_us;
            if (s_run < STEP_START_ALLOWANCE) {
                s_run++;
            }
            s_count += credit;
            check_day();
            if (s_count - s_persisted >= 20) {
                save(false);
            }
        }
    }
    if (s_dbg) {
        if (s_ev && s_ev_n < STEP_EV_MAX) {
            step_ev_t *e = &s_ev[(s_ev_head + s_ev_n) % STEP_EV_MAX];
            e->peak = peak;
            e->at_ms = (uint32_t)(now_us / 1000);
            e->r = r;
            s_ev_n++;
        } else {
            s_ev_dropped++;
        }
    }
}

static void feed_delta(int16_t delta, int64_t now_us)
{
    s_delta_mg = delta;
    if (delta > s_peak) {
        s_peak = delta;
    }
    if (delta < STEP_FALL_MG) {          /* the excursion is over */
        int16_t peak = s_peak;
        s_peak = 0;
        if (peak >= STEP_DBG_GATE_MG) {
            verdict(peak, now_us);
        }
    }
    /* A long quiet gap ends the walk: the next jolt starts a new run and is
     * allowed through without a cadence, which is what makes the watch count
     * immediately when you set off again. */
    if (s_last_candidate_us && now_us - s_last_candidate_us > 3 * STEP_MAX_INTERVAL_US) {
        s_run = 0;
    }
    if (s_pending && now_us - s_pending_us > STEP_MAX_INTERVAL_US) {
        s_pending = false;         /* a jolt that never got a partner */
    }
}

/* Simulated walking: one impulse and return per step, 110 ms apart. Returns the
 * number of steps the detector counted for the sequence. */
uint32_t svc_steps_simulate(int steps, bool noise)
{
    uint32_t before = s_count;
    static int64_t fake_us;
    if (!fake_us) {
        fake_us = esp_timer_get_time();
    }
    for (int i = 0; i < steps; i++) {
        if (noise) {
            /* +-140 mg of sway: below the rise threshold, so nothing may count */
            feed_delta((int16_t)(((i * 37) % 280) - 140), fake_us);
        } else {
            feed_delta(520, fake_us);
            feed_delta(40, fake_us + 60000);
        }
        fake_us += 500000;   /* 120 steps/min: a normal walking cadence */
    }
    return s_count - before;
}

/* Motion wake.
 *
 * A wrist flick rotates gravity between axes and leaves the magnitude near 1 g, so
 * neither the |a| deviation the step detector rides nor a signed delta on z can see
 * it: the old test fired only when the flick happened to push z downward, and needed
 * two consecutive 150 ms samples, which a 250 ms flick does not produce. Track the
 * acceleration *vector* against a slow per-axis baseline instead, at the 40 Hz this
 * task already samples at, so a flick is fully inside the window and any direction
 * counts. Costs no extra I2C - the main loop stops reading the sensor while dark. */
#define WAKE_BASE_SHIFT 7      /* ~128 samples: 3 s at 40 Hz, far slower than a flick */
static volatile bool s_wake_pending;
static int16_t s_wake_peak;
static int s_wake_consec;

/* Shape-test bookkeeping, reported in flick.log so a session reads back without a cable. */
static int s_last_quiet_ms;
static int s_last_rise_ms;
static int s_last_settle_ms;
static int s_last_act;

/* What the real sensor actually delivers, in RAM so a bench query does not depend on the
 * card or on a wear: tuning has been blind twice (too eager, then deaf), and both times
 * the useful number was the dv that never got looked at. */
static uint32_t s_stat_samp, s_stat_fire, s_stat_arm, s_stat_rq, s_stat_rw, s_stat_rs;
static uint32_t s_stat_400, s_stat_600, s_stat_800;
static int s_stat_dv_max, s_stat_dv_last, s_stat_walking;

void wd_motion_wake_stats(uint32_t *samp, uint32_t *fire, uint32_t *arm, uint32_t *rq,
                          uint32_t *rw, uint32_t *rs, uint32_t *b400, uint32_t *b600,
                          uint32_t *b800, int *dv_max, int *dv_last, int *walking)
{
    *samp = s_stat_samp; *fire = s_stat_fire; *arm = s_stat_arm;
    *rq = s_stat_rq; *rw = s_stat_rw; *rs = s_stat_rs;
    *b400 = s_stat_400; *b600 = s_stat_600; *b800 = s_stat_800;
    *dv_max = s_stat_dv_max; *dv_last = s_stat_dv_last; *walking = s_stat_walking;
}

void wd_motion_wake_stats_reset(void)
{
    s_stat_samp = s_stat_fire = s_stat_arm = s_stat_rq = s_stat_rw = s_stat_rs = 0;
    s_stat_400 = s_stat_600 = s_stat_800 = 0;
    s_stat_dv_max = 0;
}

bool wd_motion_wake_take(void)
{
    if (!s_wake_pending) {
        return false;
    }
    s_wake_pending = false;
    return true;
}

int wd_motion_wake_peak(void) { return s_wake_peak; }

/* Bench hook, in the same spirit as `ui wake`: inject the flag the sample task sets
 * so the wake path can be proved without a wrist. */
void wd_motion_wake_sim(int dv)
{
    s_wake_peak = (int16_t)(dv > 0 ? dv : wd_motion_wake_threshold() * 2);
    s_wake_pending = true;
}
/* The slider is phrased as the wrist rotation that should NOT wake it, because a
 * percentage tells nobody what the watch will actually do. Rotating the wrist by t
 * sweeps the gravity vector by 2*sin(t/2) g, so 60 deg is 1000 mg and 15 deg is 260.
 * The old curve ran 1100..300 at 8 mg a point: a whole drag of the slider moved the
 * threshold by an amount a real flick crossed anyway, which is why it felt inert. */
int wd_motion_wake_degrees(void)
{
    /* 70 deg at 0 is a deliberate turn; 16 deg at 100 is almost any movement. The old
     * curve crossed a real wrist flick (about 35 deg, 600 mg) at the middle of the
     * slider, which is why every setting felt the same: it was too sensitive everywhere. */
    return (700 - 54 * (int)g_settings.wake_sens / 10 + 5) / 10;
}

int wd_motion_wake_threshold(void)
{
    float rad = (float)wd_motion_wake_degrees() * 0.5f * 3.14159265f / 180.0f;
    return (int)(2000.0f * sinf(rad));
}

/* One line per event, rate limited, so a wear session can be read afterwards
 * without a cable. A "near" line is motion that reached the threshold once and did
 * not repeat - the shape of a flick the old rule dropped. */
static void wake_note(const char *kind, int dv, int consec)
{
    static int64_t last_us;
    int64_t now = esp_timer_get_time();
    if (now - last_us < 300000) {
        return;
    }
    last_us = now;
    FILE *f = fopen("/sdcard/flick.log", "a");
    if (!f) {
        return;
    }
    fprintf(f, "%s dv=%d thr=%d quiet=%d settle=%d act=%d\n", kind, dv,
            wd_motion_wake_threshold(), s_last_quiet_ms, s_last_settle_ms, s_last_act);
    fclose(f);
}

/* ---- wake shape test ------------------------------------------------------------
 * Split out of the sample task so the console can drive it: `flick test` pushes a
 * synthetic walk and a synthetic flick through this exact function. Tuning this on a
 * wrist costs a flash and a wear every time, and the two failure modes (too eager,
 * then too deaf) only differ by numbers that nobody can eyeball.
 */
typedef struct {
    int64_t last_above_us;
    int64_t last_quiet_us;
    int64_t act_win_start_us;
    int     act_crossings;
    bool    cand_active;
    int64_t cand_us;
    int     cand_peak;
    int     cand_quiet_ms;
    int     prev_dv;      /* to tell "motion stopped" from "still moving" */
    int     fire_peak;
} wake_st;

#define WAKE_NONE       0
#define WAKE_FIRE       1
#define WAKE_REJ_QUIET  2
#define WAKE_REJ_WALK   3
#define WAKE_REJ_SETTLE 4

#define WAKE_FLOOR_DIV  3
#define WAKE_QUIET_US   600000
#define WAKE_SETTLE_US  400000
#define WAKE_ACT_WIN_US 2000000
#define WAKE_STEADY_MG  120
static int floor_mg_test(int thr) { return thr / WAKE_FLOOR_DIV; }      /* sample-to-sample change that still counts as "held" */

/* One sample: dv is the deviation from the gravity baseline in mg, walking says the step
 * counter has seen a stride within the last couple of seconds.
 *
 * A single excursion over the threshold is not a gesture - walking makes one every step,
 * which is why the screen lit up on any trip to the kitchen. A flick is a *transient*:
 * still, a sharp edge, still again inside a quarter second. So that is the test, and no
 * part of it can be satisfied by sustained movement.
 */
static int wake_feed(wake_st *st, int dv, int thr, int64_t now_us, bool walking)
{
    const int floor_mg = thr / WAKE_FLOOR_DIV;
    /* "Quiet" has to be measured against *near-threshold* motion, not against a third of
     * it: raising the wrist to flick it is itself a few hundred mg, so a low floor made
     * the gesture disqualify its own quiet period. Crossing counts keep the low floor -
     * they are looking for cadence, and subtle movement there is noise. */
    const int quiet_floor_mg = thr / 2;
    int quiet_ms = st->last_quiet_us ? (int)((now_us - st->last_quiet_us) / 1000) : 9999;
    if (quiet_ms > 9999) {
        quiet_ms = 9999;
    }
    int prev = st->prev_dv;      /* this sample's change is measured against it */
    st->prev_dv = dv;
    if (dv > quiet_floor_mg) {
        st->last_quiet_us = now_us;
    }
    if (dv > floor_mg) {
        /* crossings inside the window: three or more is movement, not a gesture */
        if (now_us - st->act_win_start_us > WAKE_ACT_WIN_US) {
            st->act_win_start_us = now_us;
            st->act_crossings = 1;
        } else {
            st->act_crossings++;
        }
        st->last_above_us = now_us;
    }

    if (st->cand_active) {
        if (dv > st->cand_peak) {
            st->cand_peak = dv;
        }
        if (now_us - st->cand_us < WAKE_SETTLE_US) {
            return WAKE_NONE;
        }
        s_last_quiet_ms = st->cand_quiet_ms;
        s_last_rise_ms = 0;                 /* one sample edge */
        s_last_settle_ms = (int)((now_us - st->cand_us) / 1000);
        s_last_act = st->act_crossings;
        st->cand_active = false;
        /* "Settled" cannot mean "back at zero": a flick that turns the wrist to read the
         * watch is *held*, and dv stays high for seconds while the 3 s baseline catches
         * up. It means the movement stopped - back below the floor, or no longer
         * changing. Continued swing (talking hands, stirring a pot) fails both.
         * Re-check walking here too: the first stride of a walk beats the step detector
         * by a few hundred ms, so a gallop starts as a legitimate-looking candidate and
         * is only recognisable a moment later. */
        int change = dv > prev ? dv - prev : prev - dv;
        bool still_moving = change > WAKE_STEADY_MG && dv > floor_mg;
        if (!still_moving && !walking) {
            st->fire_peak = st->cand_peak;
            return WAKE_FIRE;
        }
        return WAKE_REJ_SETTLE;
    }

    if (dv > thr) {
        s_last_quiet_ms = quiet_ms;
        s_last_rise_ms = 0;
        s_last_settle_ms = 0;
        s_last_act = st->act_crossings;
        /* The step counter is the honest answer to "is this person walking", and it is
         * already running. Cadence, not this window, is what separates a stride from a
         * flick: without it the first stride looks like a perfect flick - still before,
         * sharp edge, back to rest - and lights the screen. */
        if (walking || st->act_crossings >= 3) {
            return WAKE_REJ_WALK;
        }
        if (quiet_ms < WAKE_QUIET_US / 1000) {
            return WAKE_REJ_QUIET;
        }
        st->cand_active = true;
        st->cand_us = now_us;
        st->cand_peak = dv;
        st->cand_quiet_ms = quiet_ms;
    }
    return WAKE_NONE;
}

/* Drive the shipped decision with a synthetic walk and a synthetic flick: `flick test`
 * expects no wake from the walk beyond the one every walk starts with, and exactly one
 * from the flick. */
void wd_motion_wake_test(int *walk_fires, int *flick_fires, int *held_fires,
                         int *wave_fires)
{
    /* The two shapes that matter are the held flick (which is what reading the time
     * actually looks like) and sustained waving; a flick that returns is a third. */
    int thr = wd_motion_wake_threshold();
    int64_t t = 1000000000;
    wake_st st = {0};
    int fires = 0;

    /* 120 steps a minute, each a three-sample rise and a return, for twenty seconds */
    for (int i = 0; i < 400; i++) {
        int w = i % 20;                       /* one second at 50 ms samples */
        int dv = (w < 3) ? thr + 40 + (i * 37) % 200 : thr / 5;
        /* walking=true from the second credited stride (~1 s in): cadence, not a single
         * step. The first stride is genuinely indistinguishable from a flick and the
         * one wake it can cost is accepted. */
        if (wake_feed(&st, dv, thr, t, i >= 40) == WAKE_FIRE) {
            fires++;
        }
        t += 50000;
    }
    *walk_fires = fires;

    /* twenty seconds still, a hard edge over two samples, a return, then still again */
    memset(&st, 0, sizeof(st));
    fires = 0;
    for (int i = 0; i < 400; i++) {
        int dv = thr / 5;
        if (i == 300) dv = thr * 2;
        if (i == 301) dv = thr + thr / 2;
        if (i == 302) dv = thr / 6;
        if (wake_feed(&st, dv, thr, t, false) == WAKE_FIRE) {
            fires++;
        }
        t += 50000;
    }
    *flick_fires = fires;

    /* the real gesture: turn the wrist to read the time and hold it there, so dv decays
     * only as fast as the baseline follows (about 3 s) */
    memset(&st, 0, sizeof(st));
    fires = 0;
    for (int i = 0; i < 400; i++) {
        int dv = thr / 6;
        if (i >= 300) {
            int age = i - 300;
            dv = thr * 2 - age * (thr / 20);   /* held, slowly decaying */
            if (dv < floor_mg_test(thr)) dv = floor_mg_test(thr);
        }
        if (wake_feed(&st, dv, thr, t, false) == WAKE_FIRE) {
            fires++;
        }
        t += 50000;
    }
    *held_fires = fires;

    /* stirring, waving, gesturing: big excursions, no strides, keeps changing */
    memset(&st, 0, sizeof(st));
    fires = 0;
    for (int i = 0; i < 400; i++) {
        int dv = (i % 8 < 4) ? thr + thr / 2 : thr / 4;
        if (wake_feed(&st, dv, thr, t, false) == WAKE_FIRE) {
            fires++;
        }
        t += 50000;
    }
    *wave_fires = fires;
}

static void steps_task(void *arg)
{
    (void)arg;
    int64_t baseline = 1000;      /* mg, gravity magnitude */
    int64_t last_flush_us = 0;
    wake_st wst = {0};            /* shape-test state, see wake_feed */
    while (1) {
        int16_t mg[3];
        if (!wd_imu_read_mg(mg)) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        /* magnitude of the acceleration vector; gravity alone sits near 1000 mg
         * whatever the wrist angle, so the deviation is the signal */
        int32_t mag = (int32_t)((int64_t)mg[0] * mg[0] + (int64_t)mg[1] * mg[1] +
                                (int64_t)mg[2] * mg[2]);
        /* integer sqrt, good enough at these magnitudes */
        int32_t m = 0;
        for (int32_t bit = 1 << 20; bit; bit >>= 1) {
            int32_t t = m + bit;
            if ((int64_t)t * t <= mag) {
                m = t;
            }
        }
        /* The baseline must be much slower than a step. At 1/16 the time constant
         * is 400 ms at 40 Hz, which is the same order as a 2 Hz step period, so the
         * baseline rode the step itself and cancelled most of its peak: real steps
         * arrived as 80-120 mg and were dropped by a 330 mg threshold. 1/256 is
         * 6.4 s, which ignores cadence and still follows wrist angle and drift. */
        baseline += ((int64_t)m - baseline) / 256;
        int16_t delta = (int16_t)(m - (int32_t)baseline);

        /* duplicate samples: 40 Hz polling of a 21 Hz sensor would otherwise count
         * one physical sample twice toward the two-consecutive rule */
        static int16_t last_mg[3];
        static bool have_last;
        static int32_t bx, by, bz;
        if (!have_last) {
            memcpy(last_mg, mg, sizeof(mg));
            bx = mg[0];
            by = mg[1];
            bz = mg[2];
            have_last = true;
        }
        bool fresh = memcmp(last_mg, mg, sizeof(mg)) != 0;
        if (fresh) {
            memcpy(last_mg, mg, sizeof(mg));
            bx += (mg[0] - bx) >> WAKE_BASE_SHIFT;
            by += (mg[1] - by) >> WAKE_BASE_SHIFT;
            bz += (mg[2] - bz) >> WAKE_BASE_SHIFT;
            int32_t dx = mg[0] - bx, dy = mg[1] - by, dz = mg[2] - bz;
            int32_t dv2 = dx * dx + dy * dy + dz * dz;
            int32_t dv = 0;
            for (int32_t bit = 1 << 20; bit; bit >>= 1) {
                int32_t t = dv + bit;
                if ((int64_t)t * t <= dv2) {
                    dv = t;
                }
            }
            int thr = wd_motion_wake_threshold();
            int64_t now_us0 = esp_timer_get_time();
            /* The step pipeline runs first so this sample's own stride evidence counts
             * for this sample's wake test, not the next one. */
            feed_delta(delta, now_us0);
            /* Walking is a CADENCE: two counted steps close together. Not one - a
             * deliberate flick swings the arm enough for the step detector to credit a
             * step on the gesture itself, so "a step was just counted" rejects every
             * flick and the watch goes deaf. Measured on the bench: 13620 rej-walk, zero
             * arms, zero fires, while the flicks themselves peaked at 6400 mg. */
            bool walking = s_last_step_us && s_prev_step_us
                         && (s_last_step_us - s_prev_step_us) <= 2500000
                         && (now_us0 - s_last_step_us) <= 2500000;
            s_stat_samp++;
            s_stat_dv_last = dv;
            s_stat_walking = walking;
            if (dv > s_stat_dv_max) {
                s_stat_dv_max = dv;
            }
            if (dv > 400) s_stat_400++;
            if (dv > 600) s_stat_600++;
            if (dv > 800) s_stat_800++;
            int code = wake_feed(&wst, dv, thr, now_us0, walking);
            if (code == WAKE_FIRE) {
                s_stat_fire++;
                s_wake_peak = (int16_t)wst.fire_peak;
                if (!s_wake_pending) {
                    wake_note("wake", wst.fire_peak, 1);
                }
                s_wake_pending = true;
            } else if (code != WAKE_NONE) {
                if (code == WAKE_REJ_WALK) s_stat_rw++;
                else if (code == WAKE_REJ_QUIET) s_stat_rq++;
                else s_stat_rs++;
                wake_note(code == WAKE_REJ_WALK   ? "rej-walk"
                          : code == WAKE_REJ_QUIET ? "rej-quiet"
                                                   : "rej-settle",
                          dv, 1);
            } else if (wst.cand_active) {
                s_stat_arm++;
            }
        }

        int64_t now_us = esp_timer_get_time();
        /* one reader on the bus, two consumers: the sleep service only accumulates */
        svc_sleep_feed(delta);

        if (now_us - last_flush_us > 30000000) {    /* every 30 s */
            last_flush_us = now_us;
            check_day();
            save(false);
        }
        /* 40 Hz while the panel is lit, 20 Hz while it is dark: nothing on a dark watch
         * needs a sample every 25 ms, and each one is a wake-up that keeps the CPU out of
         * light sleep. A sharp flick still spans three samples, and the threshold was
         * calibrated on data, not on this rate. */
        vTaskDelay(pdMS_TO_TICKS(g_screen_on ? 25 : 50));
    }
}

void svc_steps_start(void)
{
    load();
    check_day();
    s_ready = true;
    xTaskCreate(steps_task, "steps", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "counting from %u steps on day %ld", (unsigned)s_count, (long)s_day);
}

void svc_steps_debug(bool on)
{
    if (on && !s_ev) {
        s_ev = heap_caps_malloc(STEP_EV_MAX * sizeof(step_ev_t), MALLOC_CAP_SPIRAM);
        if (!s_ev) {
            ESP_LOGE(TAG, "no psram for the step buffer");
            s_dbg = false;
            return;
        }
    }
    if (!on && s_ev) {
        heap_caps_free(s_ev);
        s_ev = NULL;
    }
    s_dbg = on;
    s_ev_n = 0;
    s_ev_head = 0;
    s_ev_dropped = 0;
    ESP_LOGI(TAG, "debug %s, internal free %u largest %u", on ? "on" : "off",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

/* Prints the recorded excursions oldest first: `peak gap r`, one per line. */
int svc_steps_dump(void)
{
    if (!s_ev) {
        printf("ev end n=0 dropped=0 total=%u (no buffer: run 'steps dbg on' first)\n",
               (unsigned)s_count);
        return 0;
    }
    for (int i = 0; i < s_ev_n; i++) {
        step_ev_t *e = &s_ev[(s_ev_head + i) % STEP_EV_MAX];
        printf("ev %u %d %c\n", (unsigned)e->at_ms, e->peak, e->r);
    }
    printf("ev end n=%d dropped=%d total=%u\n", s_ev_n, s_ev_dropped,
           (unsigned)s_count);
    return s_ev_n;
}

bool svc_steps_ready(void) { return s_ready; }
uint32_t svc_steps_today(void) { return s_count; }
int16_t svc_steps_delta_mg(void) { return s_delta_mg; }

void svc_steps_reset(void)
{
    s_count = 0;
    s_day = today_key();
    save(true);
    ESP_LOGI(TAG, "count reset");
}

void svc_steps_flush(void)
{
    check_day();
    save(true);
    /* keep today in the week blob as well, so a reboot at 23:50 does not lose it */
    hist_push(s_day, s_count);
}
