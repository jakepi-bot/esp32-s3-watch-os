#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define WD_NOTIF_MAX 12

/* ANCS category ids we care to name; anything else shows as "Alert". */
typedef enum {
    NC_OTHER = 0, NC_INCOMING_CALL, NC_MISSED_CALL, NC_VOICEMAIL,
    NC_SOCIAL, NC_SCHEDULE, NC_EMAIL, NC_NEWS, NC_HEALTH,
    NC_BUSINESS, NC_LOCATION, NC_ENTERTAINMENT,
} ancs_category_t;

typedef struct {
    uint32_t uid;
    uint8_t  category;
    char     app[24];
    char     title[64];
    char     body[100];
    time_t   when;
    bool     read;
} wd_notif_t;

void wd_notif_init(void);

/* Thread safe: safe to call from the NimBLE host task. Does not touch LVGL. */
bool wd_notif_add(uint32_t uid, uint8_t category, const char *app,
                  const char *title, const char *body);
bool wd_notif_seen(uint32_t uid);          /* de-dupe by ANCS uid */

/* UI side (call under the LVGL lock). idx 0 is the newest. */
int  wd_notif_count(void);
int  wd_notif_unread(void);
const wd_notif_t *wd_notif_get(int idx);
void wd_notif_remove(int idx);
void wd_notif_clear_all(void);
void wd_notif_mark_all_read(void);

/* Cross-thread signal: set when a notification arrives, cleared by the UI loop. */
bool wd_notif_take_arrival(void);
