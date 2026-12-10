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
