#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Steps are counted from the QMI8658 while the wearer walks; the total belongs to
 * the local day and is flushed to NVS so a reset or a flat battery keeps it. */
void     svc_steps_start(void);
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
