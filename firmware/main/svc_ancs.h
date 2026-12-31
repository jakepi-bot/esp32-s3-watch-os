#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* Apple Notification Center Service client.
 *
 * The watch is the accessory: it advertises, the iPhone connects as GATT central,
 * and the watch then acts as GATT client on that link to read notifications out of
 * the phone. ANCS itself is hosted by the phone, so the watch advertises that UUID
 * to be recognised (as a *service* UUID - a peripheral has nothing to solicit). */
esp_err_t wd_ancs_start(void);
esp_err_t wd_ancs_pair_now(void);   /* advertise now / restart pairing */
void      wd_ancs_stop(void);
void      wd_ancs_clear_bonds(void);       /* drop every stored key */
void wd_ancs_forget_peer(void);

/* Answer a numeric-comparison prompt shown by ui_pair_prompt(). */
void wd_ancs_passkey_answer(bool accept);       /* drop the connected peer's key only */
void      wd_ancs_adv_pause(bool pause);   /* yield the radio to a Wi-Fi scan */
/* Link parameters are the largest idle cost left on this board: a connected link at
 * 30-50 ms with no slave latency wakes the radio more than twenty times a second, all
 * day, for a watch whose screen is dark. */
void wd_ancs_set_power_saver(bool on);
void wd_ancs_link_params(int *itvl_ms, int *latency, int *timeout_ms);
bool      wd_ancs_running(void);
bool      wd_ancs_connected(void);
bool      wd_ancs_encrypted(void);
bool      wd_ancs_bonded(void);            /* a phone's keys are stored */
bool      wd_ancs_adv_active(void);

/* Lightweight status for the About screen and the console. */
const char *wd_ancs_state_name(void);
/* 100..150 ms while a phone is around, 500..600 ms once nothing has connected. */
int wd_ancs_adv_interval_ms(void);
const char *wd_ancs_local_name(void);
int wd_ancs_received(void);

/* Ring buffer of the last BLE events (connect, disconnect reason, encryption
 * result). Without this a pairing failure can only be diagnosed during a live
 * serial capture, which needs the phone in hand at the same moment. */
int wd_ancs_evlog_dump(char *out, size_t cap);
void wd_ancs_adv_hex(char *adv, size_t adv_cap, char *rsp, size_t rsp_cap);
