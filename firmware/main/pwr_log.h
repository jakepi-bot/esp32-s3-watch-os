#pragma once
#include <stdbool.h>

/* Battery trace for diagnosing drain: one sample a minute, kept in PSRAM and
 * mirrored into NVS every ten, so a worn run can be read back after the watch is
 * plugged in again. Sampling never blocks the caller - it reads the PMU over I2C
 * and returns. */

void pwr_log_init(void);
void pwr_log_tick(bool screen_on);
void pwr_log_dump(void);
void pwr_log_clear(void);
void pwr_log_summary(void);   /* the card log, summarised: slope per boot/phase */
void pwr_phase_arm(int min_per);   /* 5..240 battery minutes per phase, 0 disarms */
void pwr_phase_force(int idx);     /* bench: apply one phase now, plugged or not */
int  pwr_phase_min_per(void);
int  pwr_phase_idx(void);
