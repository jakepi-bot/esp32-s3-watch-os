#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Sleep mode: the display off, taps and motion ignored, every buzz muted except
 * the alarm. The BOOT button is the only way back, and the user is told so before
 * the screen goes dark. State lives in RAM only - a reboot is a wake-up. */
void svc_night_init(void);
bool svc_night_active(void);
void svc_night_enter(void);
void svc_night_exit(void);
uint32_t svc_night_age_ms(void);
