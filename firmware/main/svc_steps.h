#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Steps are counted from the QMI8658 while the wearer walks; the total belongs to
 * the local day and is flushed to NVS so a reset or a flat battery keeps it. */
void svc_steps_start(void);

/* Set by the sample task when the wrist moved enough to mean "look at me", cleared by
 * the main loop when it wakes the panel. */
bool wd_motion_wake_take(void);
int wd_motion_wake_peak(void);
/* drive the shipped wake decision with a synthetic walk and flick; 0 and 1 expected */
void wd_motion_wake_test(int *walk_fires, int *flick_fires, int *held_fires,
                         int *wave_fires);
/* real-sensor statistics for the wake decision (RAM, since boot or last reset) */
void wd_motion_wake_stats(uint32_t *samp, uint32_t *fire, uint32_t *arm, uint32_t *rq,
                          uint32_t *rw, uint32_t *rs, uint32_t *b400, uint32_t *b600,
                          uint32_t *b800, int *dv_max, int *dv_last, int *walking);
void wd_motion_wake_stats_reset(void);
int  wd_motion_wake_threshold(void);
int  wd_motion_wake_degrees(void);   /* the rotation the setting is phrased as */
void wd_motion_wake_sim(int dv);   /* bench: pretend the wrist moved */
bool     svc_steps_ready(void);
void     svc_steps_debug(bool on);
int      svc_steps_dump(void);
uint32_t svc_steps_today(void);
/* Last 7 local days, oldest first with today last (today is the live count). */
int      svc_steps_history(uint32_t *out, int max);
int16_t  svc_steps_delta_mg(void);   /* live jolt, for the debug line */
void     svc_steps_reset(void);
void     svc_steps_flush(void);
uint32_t svc_steps_simulate(int steps, bool noise);   /* drive the detector synthetically */
