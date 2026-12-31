#pragma once
#include "lvgl.h"

void app_settings_create(lv_obj_t *parent);
void app_settings_preset_pass(const char *ssid);
void app_settings_preset_link(const char *ssid);
void app_settings_apply_bt(bool on);
void app_settings_rebuild(void);
void app_notif_create(lv_obj_t *parent);
void app_notif_rebuild(void);
void app_power_create(lv_obj_t *parent);
void app_about_create(lv_obj_t *parent);

void app_stopwatch_create(lv_obj_t *parent);
void app_timer_create(lv_obj_t *parent);
void app_timer_test(int secs);
void app_alarm_create(lv_obj_t *parent);
void app_steps_create(lv_obj_t *parent);
void app_sleep_create(lv_obj_t *parent);
void app_recorder_create(lv_obj_t *parent);
void app_recorder_rebuild(void);
void app_recorder_confirm_clear(void);
void app_recorder_sync_all(void);   /* same path as the Sync chip, for tests */
lv_obj_t *app_calc_create(lv_obj_t *parent);
