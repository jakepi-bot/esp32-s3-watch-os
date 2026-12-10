/* app_calc.c — four-function calculator for watch-os.
 *
 * Builds its UI inside `parent` (the full-screen app object created by ui.c)
 * and returns that same object. Pure LVGL 9 + libc: compiles both on the
 * ESP32-S3 target and on the Linux host under tools/preview/.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"

#define C_BG       0x000000   /* background pure black          */
#define C_FG       0xFFFFFF   /* primary text white             */
#define C_ACC      0x00D0FF   /* accent cyan                    */
#define C_DIM      0x9AA0A6   /* secondary grey                 */
#define C_KEY      0x1A1A1E   /* button background              */
#define C_KEY_PRES 0x00D0FF   /* pressed button background      */
#define C_TEXT_PRES 0x000000  /* pressed button text (black)    */

/* 410x502 layout: display band on top, 4x5 keypad below. */
#define SCR_W       410
/* Glass arc is R104 on a 410 wide panel. At y=44 that costs 19 px of inset and at
 * y=468 it costs 27 px, so a 22 px margin clipped the display row and both bottom
 * corners. These numbers are derived from the arc, not guessed. */
#define DISP_MARGIN 40        /* display side margin            */
#define DISP_TOP    46        /* display offset from top        */
#define KEYPAD_TOP  136       /* first key row top              */
#define KEY_W       76        /* 4 keys + gaps inside a 40px inset */
#define KEY_H       60
#define KEY_GAP_X   8
#define KEY_GAP_Y   6
#define KEY_LEFT    40

#define KEY_COLS    4
#define KEY_ROWS    5
#define ENTRY_MAX   15        /* max typed digits               */

/* ---------------- state ---------------- */

static lv_obj_t *s_disp;
static lv_obj_t *s_page;
static double s_acc;          /* accumulated value             */
static char   s_op;           /* pending '+','-','*','/' or 0  */
static char   s_entry[ENTRY_MAX + 1];  /* number being typed    */
static bool   s_entry_on;     /* true while user is typing     */
static bool   s_err;          /* full error state              */

/* ---------------- display ---------------- */

/* %.10g keeps full precision and trims trailing zeros; anything still
 * too wide falls back to %.4g so the one-line display never overflows. */
static void fmt_value(char *out, size_t cap, double v)
{
    if (!isfinite(v)) {
        out[0] = '\0';
        return;
    }
    snprintf(out, cap, "%.10g", v);
    if (strlen(out) > 14) {
        snprintf(out, cap, "%.4g", v);
    }
}

static void show_error(void)
{
    s_err = true;
    s_op = 0;
    s_acc = 0;
    s_entry[0] = '0';
    s_entry[1] = '\0';
    s_entry_on = false;
    lv_label_set_text(s_disp, "Error");
}

static void show_value(double v)
{
    char buf[32];
    fmt_value(buf, sizeof(buf), v);
    if (buf[0] == '\0') {
        show_error();
        return;
    }
    lv_label_set_text(s_disp, buf);
}

static void clear_all(void)
{
    s_err = false;
    s_op = 0;
    s_acc = 0;
    s_entry[0] = '0';
    s_entry[1] = '\0';
    s_entry_on = false;
    lv_label_set_text(s_disp, "0");
}

/* ---------------- arithmetic ---------------- */

static double entry_val(void)
{
    return strtod(s_entry, NULL);
}

/* Applies op left-to-right. On any failure the full error state is shown. */
static bool apply_op(char op, double a, double b, double *res)
{
    double r;
    switch (op) {
    case '+': r = a + b; break;
    case '-': r = a - b; break;
    case '*': r = a * b; break;
    case '/':
        if (b == 0.0) {
            show_error();
            return false;
        }
        r = a / b;
        break;
    default:  r = b; break;
    }
    if (!isfinite(r)) {
        show_error();
        return false;
    }
    *res = r;
    return true;
}

/* ---------------- keys ---------------- */

static void press_digit(char d)
{
    if (!s_entry_on) {
        s_entry[0] = '\0';
        s_entry_on = true;
    }
    size_t n = strlen(s_entry);
    if (n == 1 && s_entry[0] == '0') {
        if (d == '0') {
            lv_label_set_text(s_disp, s_entry);   /* keep a single 0 */
            return;
        }
        s_entry[0] = d;
        s_entry[1] = '\0';
    } else if (n >= ENTRY_MAX) {
        return;                                    /* ignore overflow */
    } else {
        s_entry[n] = d;
        s_entry[n + 1] = '\0';
    }
    lv_label_set_text(s_disp, s_entry);
}

static void press_dot(void)
{
    if (!s_entry_on) {
        strcpy(s_entry, "0.");
        s_entry_on = true;
        lv_label_set_text(s_disp, s_entry);
        return;
    }
    if (strchr(s_entry, '.') || strlen(s_entry) >= ENTRY_MAX) {
        return;
    }
    strcat(s_entry, ".");
    lv_label_set_text(s_disp, s_entry);
}

static void press_op(char op)
{
    double v = s_entry_on ? entry_val() : s_acc;
    if (s_op && s_entry_on) {
        if (!apply_op(s_op, s_acc, v, &s_acc)) {
            return;                    /* error already displayed */
        }
    } else {
        s_acc = v;                     /* first operand, or operator swap */
    }
    s_op = op;
    s_entry_on = false;
    show_value(s_acc);
}

static void press_eq(void)
{
    if (s_op) {
        double v = s_entry_on ? entry_val() : s_acc;
        if (!apply_op(s_op, s_acc, v, &s_acc)) {
            return;
        }
        s_op = 0;
    } else if (s_entry_on) {
        s_acc = entry_val();
    }
    s_entry_on = false;
    show_value(s_acc);
}

static void press_percent(void)
{
    double v = (s_entry_on ? entry_val() : s_acc) / 100.0;
    char buf[32];
    fmt_value(buf, sizeof(buf), v);
    if (buf[0] == '\0') {
        show_error();
        return;
    }
    strncpy(s_entry, buf, sizeof(s_entry) - 1);
    s_entry[sizeof(s_entry) - 1] = '\0';
    s_entry_on = true;
    lv_label_set_text(s_disp, s_entry);
}

static void press_negate(void)
{
    if (s_entry_on) {
        size_t n = strlen(s_entry);
        if (s_entry[0] == '-') {
            memmove(s_entry, s_entry + 1, n);      /* includes NUL */
        } else if (n < ENTRY_MAX) {
            memmove(s_entry + 1, s_entry, n + 1);
            s_entry[0] = '-';
        }
        lv_label_set_text(s_disp, s_entry);
    } else {
        s_acc = -s_acc;
        show_value(s_acc);
    }
}

static void press_back(void)
{
    if (!s_entry_on) {
        /* start editing the value currently shown */
        const char *t = lv_label_get_text(s_disp);
        size_t n = strlen(t);
        if (n >= sizeof(s_entry)) {
            n = sizeof(s_entry) - 1;
        }
        memcpy(s_entry, t, n);
        s_entry[n] = '\0';
        s_entry_on = true;
    }
    size_t n = strlen(s_entry);
    if (n > 1 && !(n == 2 && s_entry[0] == '-')) {
        s_entry[n - 1] = '\0';
    } else {
        s_entry[0] = '0';
        s_entry[1] = '\0';
        s_entry_on = false;
    }
    lv_label_set_text(s_disp, s_entry);
}

static void handle_key(char id)
{
    /* Any key except C recovers from the error state first, then acts. */
    if (s_err && id != 'C') {
        clear_all();
    }
    switch (id) {
    case 'C': clear_all(); break;
    case 'B': press_back(); break;
    case '=': press_eq(); break;
    case '+': case '-': case '*': case '/': press_op(id); break;
    case '%': press_percent(); break;
    case 'n': press_negate(); break;
    case '.': press_dot(); break;
    default:
        if (id >= '0' && id <= '9') {
            press_digit(id);
        }
        break;
    }
}

static void key_cb(lv_event_t *e)
{
    handle_key((char)(intptr_t)lv_event_get_user_data(e));
}

/* ---------------- UI ---------------- */

typedef struct {
    const char *label;          /* what the key shows           */
    char        id;             /* internal key code            */
    uint32_t    color;          /* text colour (pressed = black)*/
    const lv_font_t *font;
} calc_key_t;

/* Row-major, 4 columns x 5 rows.
 * digits: montserrat_28 white; functions/operators: montserrat_20. */
static const calc_key_t KEYS[KEY_COLS * KEY_ROWS] = {
    { "C",                 'C', C_DIM, &lv_font_montserrat_20 },
    { LV_SYMBOL_BACKSPACE, 'B', C_DIM, &lv_font_montserrat_20 },
    { "%",                 '%', C_ACC, &lv_font_montserrat_20 },
    { "/",                 '/', C_ACC, &lv_font_montserrat_20 },

    { "7", '7', C_FG, &lv_font_montserrat_28 },
    { "8", '8', C_FG, &lv_font_montserrat_28 },
    { "9", '9', C_FG, &lv_font_montserrat_28 },
    { LV_SYMBOL_CLOSE, '*', C_ACC, &lv_font_montserrat_20 },   /* x */

    { "4", '4', C_FG, &lv_font_montserrat_28 },
    { "5", '5', C_FG, &lv_font_montserrat_28 },
    { "6", '6', C_FG, &lv_font_montserrat_28 },
    { LV_SYMBOL_MINUS, '-', C_ACC, &lv_font_montserrat_20 },   /* - */

    { "1", '1', C_FG, &lv_font_montserrat_28 },
    { "2", '2', C_FG, &lv_font_montserrat_28 },
    { "3", '3', C_FG, &lv_font_montserrat_28 },
    { LV_SYMBOL_PLUS, '+', C_ACC, &lv_font_montserrat_20 },    /* + */

    { "0",   '0', C_FG, &lv_font_montserrat_28 },
    { ".",   '.', C_FG, &lv_font_montserrat_28 },
    { "+/-", 'n', C_ACC, &lv_font_montserrat_20 },
    { "=",   '=', C_ACC, &lv_font_montserrat_20 },
};

static void calc_on_delete(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    s_disp = NULL;
}

lv_obj_t *app_calc_create(lv_obj_t *parent)
{
    lv_obj_add_event_cb(parent, calc_on_delete, LV_EVENT_DELETE, NULL);
    s_page = parent;
    lv_obj_set_style_bg_color(parent, lv_color_hex(C_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, LV_PART_MAIN);

    s_err = false;
    s_op = 0;
    s_acc = 0;
    s_entry_on = false;
    s_entry[0] = '0';
    s_entry[1] = '\0';

    /* Display: white, montserrat_48, right aligned, one line with
     * ellipsis if the value gets too wide. */
    s_disp = lv_label_create(parent);
    lv_obj_remove_style_all(s_disp);
    lv_obj_set_width(s_disp, SCR_W - 2 * DISP_MARGIN);
    lv_obj_set_height(s_disp, lv_font_get_line_height(&lv_font_montserrat_48));
    lv_obj_set_style_text_font(s_disp, &lv_font_montserrat_48, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_disp, lv_color_hex(C_FG), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_disp, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_label_set_long_mode(s_disp, LV_LABEL_LONG_DOT);
    lv_obj_align(s_disp, LV_ALIGN_TOP_RIGHT, -DISP_MARGIN, DISP_TOP);
    lv_label_set_text(s_disp, "0");

    for (int i = 0; i < KEY_COLS * KEY_ROWS; i++) {
        const calc_key_t *k = &KEYS[i];
        int col = i % KEY_COLS;
        int row = i / KEY_COLS;

        lv_obj_t *b = lv_obj_create(parent);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, KEY_W, KEY_H);
        lv_obj_set_pos(b,
                       KEY_LEFT + col * (KEY_W + KEY_GAP_X),
                       KEYPAD_TOP + row * (KEY_H + KEY_GAP_Y));
        lv_obj_set_style_radius(b, 16, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_KEY), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_KEY_PRES),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
        /* Text colour/font live on the button so they cascade to the
         * label, including the pressed state (the label resolves
         * inherited props against the *parent's* state). */
        lv_obj_set_style_text_color(b, lv_color_hex(k->color), LV_PART_MAIN);
        lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT_PRES),
                                    LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_text_font(b, k->font, LV_PART_MAIN);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)k->id);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, k->label);
        lv_obj_center(l);
    }

    return parent;
}
