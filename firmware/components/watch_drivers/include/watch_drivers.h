#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- PMU: AXP2101 @ 0x34 ---------------- */
#define WD_PMU_ADDR 0x34

bool wd_pmu_init(i2c_master_bus_handle_t bus);
int  wd_pmu_battery_pct(void);   /* 0..100, -1 unknown */
int  wd_pmu_battery_mv(void);
/* Signed battery current in mA: negative while discharging, positive while charging,
 * -9999 when the reading failed. Backs any claim about power draw. */
int  wd_pmu_batt_ma(void);
int  wd_pmu_raw(uint8_t reg);   /* one PMU register, for decoding readings */
bool wd_pmu_charging(void);
bool wd_pmu_vbus_in(void);
bool wd_pmu_battery_present(void);
int  wd_pmu_temp_c10(void);      /* decidegrees C, -9999 unknown */
int  wd_pmu_temp_raw(void);      /* raw 0x3C/0x3D, -1 on error */
int  wd_pmu_pwrkey_poll(void);   /* 1 = short press seen this poll */
void wd_pmu_poweroff(void);

/* ---------------- RTC: PCF85063A @ 0x51 ---------------- */
#define WD_RTC_ADDR 0x51

bool wd_rtc_init(i2c_master_bus_handle_t bus);
bool wd_rtc_read(struct tm *out_utc);
bool wd_rtc_write(const struct tm *utc);
bool wd_rtc_power_lost(void);    /* oscillator-stop flag seen at init */

/* ---------------- IMU: QMI8658A @ 0x6B ---------------- */
#define WD_IMU_ADDR 0x6B

bool wd_imu_init(i2c_master_bus_handle_t bus);
bool wd_imu_read_mg(int16_t mg[3]);   /* milli-g per axis */

/* ---------------- Vibration motor: GPIO18, LEDC ---------------- */
typedef enum {
    WD_HAPTIC_TAP = 0,
    WD_HAPTIC_DOUBLE,
    WD_HAPTIC_LONG,
    WD_HAPTIC_TRIPLE,
    WD_HAPTIC_ALARM,        /* three long buzzes: an alarm, not a nudge */
    WD_HAPTIC_COUNT,
} wd_haptic_t;

bool wd_motor_init(void);
bool wd_motor_ready(void);
void wd_motor_set(uint8_t duty);          /* 0 = off, 255 = full */
void wd_motor_stop(void);
void wd_motor_play(wd_haptic_t p);
/* Silence every buzz except an alarm. Sleep mode holds this on: a nudge at 3 a.m.
 * is not worth waking for, an alarm is the whole point of going to bed. */
void wd_motor_set_muted(bool muted);
bool wd_motor_muted(void);
/* Plays through the mute - svc_alarm is the only caller that should use it. */
void wd_motor_play_urgent(wd_haptic_t p);
/* Buzz strength, 0..100 (%). Maps to 80..255 of LEDC duty, so 100 is stronger than
 * the old fixed 190-210 and 0 is a light tick rather than silence. */
void wd_motor_set_level(uint8_t pct);        /* non-blocking pattern */

/* ---------------- Touch probe: FT6x36-class @ 0x38 ---------------- */
#define WD_TOUCH_ADDR 0x38

bool wd_touch_probe_init(i2c_master_bus_handle_t bus);
int  wd_touch_probe(int *x, int *y);   /* returns point count, -1 on bus error */
int  wd_touch_power_mode(void);        /* 0xA5: 0 active, 1 monitor, 2 standby, 3 hibernate */
bool wd_touch_set_int_mode(void);       /* 0xA4=1: assert INT on touch, in monitor mode too */

#ifdef __cplusplus
}
#endif
