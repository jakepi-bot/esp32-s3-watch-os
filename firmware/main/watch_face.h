#pragma once
#include <stdbool.h>
#include <time.h>
#include "lvgl.h"

typedef struct {
    const char *name;
    void (*create)(lv_obj_t *parent);
    void (*update)(const struct tm *now, int batt_pct, bool charging);
    void (*destroy)(void);
} watch_face_t;

extern const watch_face_t face_digital;
extern const watch_face_t face_minimal;
extern const watch_face_t face_info;

#define WATCH_FACE_COUNT 3
