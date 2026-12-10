/* Host-side face renderer: draws a watch face to a PPM, no hardware involved. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lvgl.h"
#include "settings.h"
#include "watch_face.h"

#define W 410
#define H 502

static uint16_t fb[W * H];

settings_t g_settings;

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    int w = lv_area_get_width(area);
    int h = lv_area_get_height(area);
    for (int y = 0; y < h; y++) {
        uint16_t *src = (uint16_t *)px + y * w;
        uint16_t *dst = fb + (area->y1 + y) * W + area->x1;
        memcpy(dst, src, (size_t)w * sizeof(uint16_t));
    }
    lv_display_flush_ready(disp);
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror("fopen");
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = fb[i];
        unsigned char r = (unsigned char)(((c >> 11) & 0x1F) * 255 / 31);
        unsigned char g = (unsigned char)(((c >> 5) & 0x3F) * 255 / 63);
        unsigned char b = (unsigned char)((c & 0x1F) * 255 / 31);
        fputc(r, f);
        fputc(g, f);
        fputc(b, f);
    }
    fclose(f);
}

extern const watch_face_t face_digital;
extern const watch_face_t face_minimal;

int main(int argc, char **argv)
{
    const char *which = (argc > 1) ? argv[1] : "digital";
    const char *out = (argc > 2) ? argv[2] : "out.ppm";
    int hour = (argc > 3) ? atoi(argv[3]) : 17;
    int minute = (argc > 4) ? atoi(argv[4]) : 47;
    g_settings.use_24h = (hour >= 0);
    if (argc > 5) {
        g_settings.use_24h = atoi(argv[5]) ? true : false;
    }
    g_settings.show_seconds = (argc > 6) ? (atoi(argv[6]) != 0) : false;

    lv_init();
    lv_display_t *disp = lv_display_create(W, H);
    static uint8_t buf[W * 100 * 2];
    lv_display_set_buffers(disp, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);

    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_black(), 0);
    lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);

    lv_obj_t *holder = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(holder);
    lv_obj_set_size(holder, W, H);
    lv_obj_set_pos(holder, 0, 0);

    const watch_face_t *face = (strcmp(which, "analog") == 0) ? &face_minimal : &face_digital;
    face->create(holder);

    struct tm now = {0};
    now.tm_year = 126;
    now.tm_mon = 11;
    now.tm_mday = 5;
    now.tm_wday = 6;
    now.tm_hour = hour < 0 ? -hour : hour;
    now.tm_min = minute;
    now.tm_sec = 23;
    face->update(&now, 84, false);

    for (int i = 0; i < 8; i++) {
        lv_timer_handler();
    }
    lv_refr_now(NULL);
    write_ppm(out);
    printf("wrote %s (%s %02d:%02d 24h=%d)\n", out, face->name, now.tm_hour, now.tm_min,
           g_settings.use_24h);
    return 0;
}
