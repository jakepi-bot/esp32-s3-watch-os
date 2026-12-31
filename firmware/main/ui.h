#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

void ui_start(void);
void ui_tick(void);
void ui_set_face(int idx, bool persist);
void ui_set_brightness(uint8_t pct);
void ui_back(void);
void ui_go_home(void);
void ui_notif_dot_refresh(void);
void ui_notif_dot_debug(void);
/* Lists interactive objects smaller than a fingertip (44 px). Returns how many. */
int  ui_audit_targets(char *buf, size_t len);
void ui_alarm_show(void);
void ui_alarm_hide(void);
void ui_refresh_app(void);
void ui_open_app(void (*create)(lv_obj_t *parent));
void ui_dump(void);
void ui_toast(const char *msg);
void ui_toast_for(const char *msg, uint32_t ms);
/* Pairing: show the six-digit code, and for numeric comparison wait for a tap.
 * Safe to call from the BLE host task. */
void ui_pair_prompt(uint16_t conn, uint32_t passcode, bool need_confirm);
void ui_pair_dismiss(void);
void ui_white(bool on);
void ui_sheet(uint32_t rgb, bool on);
int ui_audit_corners(char *out, size_t cap);   /* transient banner; safe to call from any task */
void ui_scroll_to(int y);
uint32_t ui_render_count(void);
const char *ui_view_name(void);
bool ui_app_showing(void (*create)(lv_obj_t *parent));
