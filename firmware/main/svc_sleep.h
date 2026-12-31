#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Sleep tracking from the wrist accelerometer.
 *
 * One minute epochs of activity, scored sleep/wake with Cole-Kripke (Cole et al.
 * 1992, the weights actigraphy still uses for adult rest/activity records). It is
 * not polysomnography and it cannot stage sleep: it answers "when was the wearer
 * still for long enough to be asleep", which is what total sleep time, efficiency
 * and awakenings are built from.
 *
 * The accelerometer stream comes from the step service (one reader on the I2C bus,
 * ~40 Hz); svc_sleep_feed() is called from that task and only accumulates. */
#define SLEEP_SEGS 96   /* 5-minute slots across the night, 8 hours */

typedef struct {
    int32_t  date;        /* YYYYMMDD of the morning you woke */
    uint16_t bed_m;       /* local minutes after midnight, sleep onset */
    uint16_t wake_m;      /* local minutes after midnight, final wake */
    uint16_t asleep_m;
    uint16_t waso_m;      /* wake after sleep onset */
    uint8_t  awakenings;
    uint8_t  eff_pct;     /* asleep / in bed */
} sleep_night_t;

void svc_sleep_start(void);
/* Called from the step task for every accelerometer sample (~40 Hz). */
void svc_sleep_feed(int16_t delta_mg);
/* Call at least once a second; it rolls the epoch itself. */
void svc_sleep_poll(void);
bool svc_sleep_last(sleep_night_t *out);
/* 5-minute slots from sleep onset: 0 no data, 1 sleep, 2 wake. Returns the slot
 * count belonging to the stored night. */
int  svc_sleep_segments(uint8_t *out, int max);
/* Bench hooks: a synthetic night (so the app and the scoring can be seen without
 * waiting for morning), and a reset. */
void svc_sleep_sim(void);
void svc_sleep_clear(void);
/* Live state for the console: "epoch 42/60, counts 3, state sleep". */
void svc_sleep_status(char *buf, int len);
