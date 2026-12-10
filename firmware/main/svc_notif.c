#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs.h"
#include "svc_notif.h"

/* Montserrat has no emoji and no CJK, so a multi-byte glyph renders as one square
 * per byte. Keep ASCII and the two-byte Latin-1 range (accented letters exist) and
 * drop everything above it, which turns "Reacted X to: Y Photo" into readable text
 * instead of four boxes. Truncation never splits a sequence because we copy whole
 * code points only. */
static void notif_clean(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)src;
    while (*s && o + 1 < cap) {
        int len = 1;
        if (*s >= 0xF0) {
            len = 4;                 /* emoji, symbols */
        } else if (*s >= 0xE0) {
            len = 3;                 /* CJK, misc symbols */
        } else if (*s >= 0xC0) {
            len = 2;                 /* Latin-1 accents: keep */
        }
        if (len <= 2) {
            for (int i = 0; i < len && s[i] && o + 1 < cap; i++) {
                dst[o++] = (char)s[i];
            }
            s += len;
        } else {
            s += len;                /* drop the whole sequence */
        }
    }
    dst[o] = '\0';
    /* 4-byte and 3-byte runs often leave doubled spaces behind */
    for (size_t i = 1; dst[i]; i++) {
        if (dst[i] == ' ' && dst[i - 1] == ' ') {
            memmove(&dst[i], &dst[i + 1], strlen(&dst[i + 1]) + 1);
            i--;
        }
    }
}

static const char *TAG = "notif";

/* A cleared alert comes back because iOS re-pushes the notification list after every
 * reconnect, with fresh UIDs that the RAM de-dupe cannot recognise. So remember the
 * *content* of everything seen, on flash, and drop repeats inside a window. */
#define KNOWN_MAX 40
#define KNOWN_WINDOW_S (6 * 3600)

typedef struct {
    uint32_t hash;
    uint32_t when;
} known_t;

static known_t s_known[KNOWN_MAX];
static int s_known_n;

static uint32_t content_hash(const char *app, const char *title, const char *body)
{
    const char *parts[3] = {app ? app : "", title ? title : "", body ? body : ""};
    uint32_t h = 2166136261u;
    for (int i = 0; i < 3; i++) {
        for (const char *p = parts[i]; *p; p++) {
            h ^= (uint8_t)*p;
            h *= 16777619u;
        }
        h ^= '|';
        h *= 16777619u;
    }
    return h ? h : 1;
}

static void known_save(void)
{
    nvs_handle_t h;
    if (nvs_open("notif", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_blob(h, "seen", s_known, sizeof(known_t) * (size_t)s_known_n);
    nvs_commit(h);
    nvs_close(h);
}

static void known_load(void)
{
    nvs_handle_t h;
    if (nvs_open("notif", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t sz = sizeof(s_known);
    if (nvs_get_blob(h, "seen", s_known, &sz) == ESP_OK) {
        s_known_n = (int)(sz / sizeof(known_t));
        if (s_known_n > KNOWN_MAX) {
            s_known_n = KNOWN_MAX;
        }
    }
    nvs_close(h);
}

static bool known_has(uint32_t hash)
{
    uint32_t now = (uint32_t)time(NULL);
    for (int i = 0; i < s_known_n; i++) {
        if (s_known[i].hash != hash) {
            continue;
        }
        return (uint32_t)(now - s_known[i].when) < KNOWN_WINDOW_S;   /* unsigned: survives a stale clock */
    }
    return false;
}

static void known_add(uint32_t hash)
{
    uint32_t now = (uint32_t)time(NULL);
    for (int i = 0; i < s_known_n; i++) {
        if (s_known[i].hash == hash) {
            s_known[i].when = now;      /* refresh the window */
            known_save();
            return;
        }
    }
    if (s_known_n == KNOWN_MAX) {
        memmove(&s_known[0], &s_known[1], sizeof(known_t) * (KNOWN_MAX - 1));
        s_known_n = KNOWN_MAX - 1;
    }
    s_known[s_known_n].hash = hash;
    s_known[s_known_n].when = now;
    s_known_n++;
    known_save();
}

static wd_notif_t s_items[WD_NOTIF_MAX];   /* [0] newest */
static int s_count;
static SemaphoreHandle_t s_lock;
static volatile bool s_arrived;

void wd_notif_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    s_count = 0;
    known_load();
    ESP_LOGI(TAG, "store ready, %d slots, %d known contents", WD_NOTIF_MAX, s_known_n);
}

static void lock(void)   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

bool wd_notif_seen(uint32_t uid)
{
    bool seen = false;
    lock();
    for (int i = 0; i < s_count; i++) {
        if (s_items[i].uid == uid) {
            seen = true;
            break;
        }
    }
    unlock();
    return seen;
}

bool wd_notif_add(uint32_t uid, uint8_t category, const char *app,
                  const char *title, const char *body)
{
    if (wd_notif_seen(uid)) {
        ESP_LOGI(TAG, "uid %u already stored, dropped", (unsigned)uid);
        return false;
    }
    uint32_t hash = content_hash(app, title, body);
    if (known_has(hash)) {
        ESP_LOGI(TAG, "content already seen, dropped: %s / %s", app ? app : "", title ? title : "");
        return false;
    }
    lock();
    if (s_count == WD_NOTIF_MAX) {
        memmove(&s_items[1], &s_items[0], sizeof(wd_notif_t) * (WD_NOTIF_MAX - 1));
        s_count = WD_NOTIF_MAX - 1;
    } else {
        memmove(&s_items[1], &s_items[0], sizeof(wd_notif_t) * s_count);
        s_count++;
    }
    wd_notif_t *n = &s_items[0];
    memset(n, 0, sizeof(*n));
    n->uid = uid;
    n->category = category;
    n->when = time(NULL);
    n->read = false;
    notif_clean(n->app, sizeof(n->app), app ? app : "Alert");
    notif_clean(n->title, sizeof(n->title), title ? title : "");
    notif_clean(n->body, sizeof(n->body), body ? body : "");
    s_arrived = true;
    unlock();
    known_add(hash);
    ESP_LOGI(TAG, "added uid=%u cat=%u app=%s title=%s", (unsigned)uid, category,
             n->app, n->title);
    return true;
}

int wd_notif_count(void)
{
    lock();
    int c = s_count;
    unlock();
    return c;
}

int wd_notif_unread(void)
{
    lock();
    int c = 0;
    for (int i = 0; i < s_count; i++) {
        if (!s_items[i].read) {
            c++;
        }
    }
    unlock();
    return c;
}

const wd_notif_t *wd_notif_get(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return NULL;
    }
    return &s_items[idx];
}

void wd_notif_remove(int idx)
{
    lock();
    if (idx >= 0 && idx < s_count) {
        memmove(&s_items[idx], &s_items[idx + 1],
                sizeof(wd_notif_t) * (size_t)(s_count - idx - 1));
        s_count--;
    }
    unlock();
}

void wd_notif_clear_all(void)
{
    lock();
    s_count = 0;
    memset(s_items, 0, sizeof(s_items));
    unlock();
    ESP_LOGI(TAG, "cleared");
}

void wd_notif_mark_all_read(void)
{
    lock();
    for (int i = 0; i < s_count; i++) {
        s_items[i].read = true;
    }
    unlock();
}

bool wd_notif_take_arrival(void)
{
    bool a = s_arrived;
    s_arrived = false;
    return a;
}
