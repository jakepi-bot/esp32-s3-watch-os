#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define WD_REC_DIR      "/sdcard/rec"
#define WD_REC_MAX      32
#define WD_REC_NAME_MAX 48

typedef struct {
    char name[WD_REC_NAME_MAX];   /* file name inside WD_REC_DIR */
    uint32_t bytes;
    uint32_t seconds;
    bool sent;
} wd_rec_t;

/* storage + audio */
esp_err_t wd_rec_storage_init(void);     /* mounts the card, makes WD_REC_DIR */
bool      wd_rec_storage_ready(void);
bool      wd_rec_mic_ready(void);
bool      wd_rec_mic_selftest(int seconds);   /* capture and print peak/rms */

/* capture */
esp_err_t wd_rec_start(void);
esp_err_t wd_rec_stop(void);
bool      wd_rec_active(void);
uint32_t  wd_rec_seconds(void);

/* library */
int  wd_rec_list(wd_rec_t *out, int max);
bool wd_rec_play(const char *name);
bool wd_rec_mark_sent(const char *name);
bool wd_rec_delete(const char *name);
/* peak/rms over the decoded audio, for `rec stats`. Lives here rather than in the
 * console because only this file knows how the file is encoded. */
bool wd_rec_stats(const char *name, uint32_t *peak, double *rms,
                  uint32_t *samples, uint32_t *seconds);

/* upload to the Hermes voice-note endpoint */
typedef enum { WD_UP_OK, WD_UP_NO_ENDPOINT, WD_UP_NO_WIFI, WD_UP_FAILED } wd_up_result_t;
wd_up_result_t wd_rec_upload(const char *name);
int wd_rec_ping(void);   /* GET <origin>/health: 200 ok, negative = local problem */
const char *wd_rec_last_error(void);
