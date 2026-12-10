#pragma once
#include <stdbool.h>

void svc_alarm_init(void);
/* Call about once a second: fires the alarm when the clock reaches it. */
void svc_alarm_poll(void);
bool svc_alarm_ringing(void);
/* Ring right now, regardless of the clock: used by `alarm test`. */
void svc_alarm_fire_now(void);
void svc_alarm_stop(void);
