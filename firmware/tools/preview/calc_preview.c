/* Host-side calculator preview: renders main/apps_calc.c to a PPM.
 *
 * Display setup (flush callback, buffers, screen) mirrors harness.c so the
 * preview renders exactly like the face preview does.
 *
 * Usage: calc_preview <out.ppm> [calc|err|long|press]
 *   calc  - 7 x 8 / 2 =  -> "28"        (default)
 *   err   - 5 / 0 =      -> "Error"
 *   long  - 15 digits    -> ellipsis
 *   press - keys pressed, one key held (pressed style: cyan bg/black text)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"

#define W 410
#define H 502

static uint16_t fb[W * H];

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

/* Declared by the parent (main/apps.h); defined in main/apps_calc.c. */
lv_obj_t *app_calc_create(lv_obj_t *parent);

/* Find a keypad button by the text on its label. Buttons are the clickable
 * direct children of the app root; the display label is not clickable. */
static lv_obj_t *find_key(lv_obj_t *root, const char *label)
{
    int32_t n = lv_obj_get_child_count(root);
    for (int32_t i = 0; i < n; i++) {
        lv_obj_t *btn = lv_obj_get_child(root, i);
        if (!lv_obj_has_flag(btn, LV_OBJ_FLAG_CLICKABLE)) {
            continue;
        }
        int32_t m = lv_obj_get_child_count(btn);
        for (int32_t j = 0; j < m; j++) {
            lv_obj_t *c = lv_obj_get_child(btn, j);
            if (lv_obj_check_type(c, &lv_label_class) &&
                strcmp(lv_label_get_text(c), label) == 0) {
                return btn;
            }
        }
    }
    return NULL;
}

static void press(lv_obj_t *root, const char *label)
{
    lv_obj_t *btn = find_key(root, label);
    if (!btn) {
        fprintf(stderr, "key not found: '%s'\n", label);
        exit(2);
    }
    lv_obj_send_event(btn, LV_EVENT_CLICKED, NULL);
}

static const char *display_text(lv_obj_t *root)
{
    int32_t n = lv_obj_get_child_count(root);
    for (int32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(root, i);
        if (lv_obj_check_type(c, &lv_label_class) &&
            !lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)) {
            return lv_label_get_text(c);
        }
    }
    return "(no display)";
}

int main(int argc, char **argv)
{
    const char *out = (argc > 1) ? argv[1] : "calc.ppm";
    const char *mode = (argc > 2) ? argv[2] : "calc";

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

    app_calc_create(holder);

    if (strcmp(mode, "err") == 0) {
        press(holder, "5");
        press(holder, "/");
        press(holder, "0");
        press(holder, "=");
    } else if (strcmp(mode, "long") == 0) {
        for (int i = 0; i < 15; i++) {
            press(holder, "9");
        }
    } else if (strcmp(mode, "press") == 0) {
        press(holder, "7");
        press(holder, LV_SYMBOL_CLOSE);
        press(holder, "8");
        press(holder, "/");
        press(holder, "2");
        press(holder, "=");
        /* hold one key down to exercise the pressed style */
        lv_obj_add_state(find_key(holder, "5"), LV_STATE_PRESSED);
        lv_obj_add_state(find_key(holder, LV_SYMBOL_PLUS), LV_STATE_PRESSED);
    } else {
        press(holder, "7");
        press(holder, LV_SYMBOL_CLOSE);   /* x */
        press(holder, "8");
        press(holder, "/");
        press(holder, "2");
        press(holder, "=");
    }

    for (int i = 0; i < 8; i++) {
        lv_timer_handler();
    }
    lv_refr_now(NULL);
    write_ppm(out);
    printf("wrote %s mode=%s display=\"%s\" font48_lh=%d font28_lh=%d\n",
           out, mode, display_text(holder),
           lv_font_get_line_height(&lv_font_montserrat_48),
           lv_font_get_line_height(&lv_font_montserrat_28));
    return 0;
}
