#pragma once
#include <stdbool.h>
#include <time.h>

void svc_time_init(void);
/* Network time. Cheap to call: it no-ops while a sync is running. Call it whenever
 * Wi-Fi is up and the phone is not connected; the caller decides the cadence. */
void   svc_time_sync_ntp(void);
bool   svc_time_ntp_busy(void);
time_t svc_time_last_sync(void);        /* 0 = never synced this boot */
long long svc_time_epoch_utc(void);     /* what the RTC says, no tz offset */
bool   svc_time_set_epoch(time_t utc);  /* RTC and system clock together */
bool svc_time_now(struct tm *local_out);        /* RTC(UTC) + tz offset */
bool svc_time_set_local(const struct tm *local);
bool svc_time_valid(void);
