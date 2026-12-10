#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "apps.h"
#include "settings.h"
#include "svc_conn.h"
#include "svc_rec.h"
#include "ui.h"
#include "watch_drivers.h"
#include "bsp/esp-bsp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#define C_FG   0xFFFFFF
#define C_DIM  0x8A8F98
#define C_ACC  0x00D0FF
#define C_TILE 0x141414
#define C_RED  0xFF6B6B
#define C_OK   0x6BE585

static const char *TAG = "recapp";

static lv_obj_t *s_big, *s_status, *s_btn, *s_btn_lbl, *s_list, *s_upload_note;
static lv_obj_t *s_sync_lbl;
static lv_obj_t *s_dlg;      /* the delete-all dialog, owned by the page */
static lv_timer_t *s_tick;
static lv_obj_t *s_page;
static bool s_uploading;

void app_recorder_rebuild(void);

/* ui_open_app() empties the app container with lv_obj_clean(), which deletes the
 * children but never the container itself - so a delete handler on `parent` never
 * fires and the LVGL timer would keep running against freed labels. This tiny child
 * is guaranteed to be deleted, which is what tears the timer down. */
static void cleanup_guard(lv_obj_t *parent, lv_event_cb_t cb)
{
    lv_obj_t *g = lv_obj_create(parent);
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, 1, 1);
    lv_obj_add_event_cb(g, cb, LV_EVENT_DELETE, NULL);
}

static void on_delete(lv_event_t *e)
{
    /* ignore a late delete of a page that has already been replaced */
    if (lv_event_get_target_obj(e) != s_page) {
        return;
    }
    s_page = NULL;
    if (s_tick) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    s_big = s_status = s_btn_lbl = s_list = s_upload_note = NULL;
}

/* The button used to be relabelled only inside its own click handler, so a note
 * started or stopped with the power key left the page showing the opposite state. */
static bool s_btn_rec;

static void sync_button(void)
{
    if (!s_btn_lbl || !lv_obj_is_valid(s_btn_lbl)) {
        return;
    }
    bool rec = wd_rec_active();
    if (rec == s_btn_rec) {
        return;
    }
    s_btn_rec = rec;
    lv_label_set_text(s_btn_lbl, rec ? "Stop" : "Record");
    if (s_btn && lv_obj_is_valid(s_btn)) {
        lv_obj_set_style_bg_color(s_btn, lv_color_hex(rec ? C_RED : C_ACC), 0);
    }
}

static void tick_cb(lv_timer_t *t)
{
    if (!s_big || !lv_obj_is_valid(s_big)) {
        lv_timer_delete(t);
        s_tick = NULL;
        return;
    }
    sync_button();
    if (wd_rec_active()) {
        uint32_t s = wd_rec_seconds();
        char buf[16];
        snprintf(buf, sizeof(buf), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
        lv_label_set_text(s_big, buf);
    } else if (!s_uploading) {
        lv_label_set_text(s_big, "--:--");
    }
}

static void rec_toggle_cb(lv_event_t *e)
{
    (void)e;
    if (wd_rec_active()) {
        wd_rec_stop();
        lv_label_set_text(s_btn_lbl, "Record");
        if (s_btn && lv_obj_is_valid(s_btn)) {
            lv_obj_set_style_bg_color(s_btn, lv_color_hex(C_ACC), 0);
        }
        lv_label_set_text(s_status, "saved to card");
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_DOUBLE);
        }
        app_recorder_rebuild();
        return;
    }
    esp_err_t err = wd_rec_start();
    if (err == ESP_OK) {
        lv_label_set_text(s_btn_lbl, "Stop");
        if (s_btn && lv_obj_is_valid(s_btn)) {
            lv_obj_set_style_bg_color(s_btn, lv_color_hex(C_RED), 0);
        }
        lv_label_set_text(s_status, "recording");
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_TAP);
        }
    } else {
        lv_label_set_text_fmt(s_status, "%s", wd_rec_last_error());
    }
}

static void play_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    lv_label_set_text_fmt(s_status, "playing %.24s", name);
    wd_rec_play(name);
    lv_label_set_text(s_status, "ready");
}

static void upload_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    if (s_uploading) {
        return;
    }
    s_uploading = true;
    if (s_big) {
        lv_label_set_text(s_big, "sending");
    }
    if (s_status) {
        lv_label_set_text_fmt(s_status, "uploading %.20s", name);
    }
    wd_up_result_t r = wd_rec_upload(name);
    s_uploading = false;
    if (s_status) {
        switch (r) {
        case WD_UP_OK:
            lv_obj_set_style_text_color(s_status, lv_color_hex(C_OK), 0);
            lv_label_set_text(s_status, "sent to Hermes");
            if (g_settings.vibe_on) {
                wd_motor_play(WD_HAPTIC_DOUBLE);
            }
            break;
        case WD_UP_NO_ENDPOINT:
            lv_obj_set_style_text_color(s_status, lv_color_hex(C_RED), 0);
            lv_label_set_text(s_status, "set the Hermes endpoint in Settings");
            break;
        case WD_UP_NO_WIFI:
            lv_obj_set_style_text_color(s_status, lv_color_hex(C_RED), 0);
            lv_label_set_text(s_status, "join a wi-fi network first");
            break;
        default:
            lv_obj_set_style_text_color(s_status, lv_color_hex(C_RED), 0);
            lv_label_set_text_fmt(s_status, "%s", wd_rec_last_error());
            break;
        }
    }
    app_recorder_rebuild();
}

static void del_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    wd_rec_delete(name);
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    app_recorder_rebuild();
}

/* Sync every unsent recording on our own task: an upload takes seconds and the
 * LVGL task must keep painting while it runs. */
static volatile bool s_syncing;
static volatile int s_sync_done, s_sync_total;

static void sync_task(void *arg)
{
    (void)arg;
    wd_rec_t rs[WD_REC_MAX];
    int n = wd_rec_list(rs, WD_REC_MAX);
    int total = 0;
    for (int i = 0; i < n; i++) {
        if (!rs[i].sent) {
            total++;
        }
    }
    s_sync_total = total;
    s_sync_done = 0;
    bool failed = false;
    int broken = 0;
    for (int i = 0; i < n && total > 0; i++) {
        if (rs[i].sent) {
            continue;
        }
        /* A 44-byte header-only take from an aborted press can never be accepted -
         * the server answers 415 - and retrying it every sync blocks nothing but
         * the status line. Skip it and say so. */
        if (rs[i].bytes < 1024) {
            broken++;
            s_sync_done++;
            continue;
        }
        if (wd_rec_upload(rs[i].name) != WD_UP_OK) {
            failed = true;
            break;
        }
        s_sync_done++;
        if (bsp_display_lock(1000)) {
            if (s_status) {
                lv_label_set_text_fmt(s_status, "uploaded %d of %d", s_sync_done, total);
            }
            app_recorder_rebuild();
            bsp_display_unlock();
        }
    }
    s_syncing = false;
    if (bsp_display_lock(1000)) {
        if (s_sync_lbl && lv_obj_is_valid(s_sync_lbl)) {
            lv_label_set_text(s_sync_lbl, "Sync");
        }
        if (s_status) {
            if (s_sync_done == 0) {
                lv_obj_set_style_text_color(s_status, lv_color_hex(C_DIM), 0);
                lv_label_set_text(s_status, total ? "nothing uploaded" : "nothing to upload");
            } else if (failed) {
                lv_obj_set_style_text_color(s_status, lv_color_hex(C_RED), 0);
                lv_label_set_text_fmt(s_status, "uploaded %d of %d: %s", s_sync_done, total,
                                      wd_rec_last_error());
            } else if (broken) {
                lv_obj_set_style_text_color(s_status, lv_color_hex(C_OK), 0);
                lv_label_set_text_fmt(s_status, "uploaded %d, %d unreadable skipped",
                                      s_sync_done - broken, broken);
            } else {
                lv_obj_set_style_text_color(s_status, lv_color_hex(C_OK), 0);
                lv_label_set_text_fmt(s_status, "uploaded %d - Hermes files it", s_sync_done);
            }
        }
        app_recorder_rebuild();
        bsp_display_unlock();
    }
    if (s_sync_done > 0) {
        ui_toast("uploaded, note appears shortly");
    } else if (failed) {
        ui_toast(wd_rec_last_error());
    }
    if (s_sync_done > 0 && g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_DOUBLE);
    }
    vTaskDeleteWithCaps(NULL);
}

/* Every interaction answers: a tap that produces no visible change reads as a
 * dead button. The chip flips to "Syncing", the status line counts, a toast says
 * what is happening, and the wrist gets a tap. */
void app_recorder_sync_all(void)
{
    if (s_syncing) {
        ui_toast("already uploading");
        return;
    }
    wd_rec_t rs[WD_REC_MAX];
    int n = wd_rec_list(rs, WD_REC_MAX);
    int unsent = 0;
    for (int i = 0; i < n; i++) {
        if (!rs[i].sent) {
            unsent++;
        }
    }
    if (unsent == 0) {
        ui_toast(n ? "everything is uploaded" : "nothing to upload");
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_TAP);
        }
        return;
    }
    s_syncing = true;
    if (s_status) {
        lv_obj_set_style_text_color(s_status, lv_color_hex(C_DIM), 0);
        lv_label_set_text_fmt(s_status, "uploading 0 of %d", unsent);
    }
    if (s_sync_lbl && lv_obj_is_valid(s_sync_lbl)) {
        lv_label_set_text(s_sync_lbl, "Syncing");
    }
    char msg[40];
    snprintf(msg, sizeof(msg), "uploading %d to Hermes", unsent);
    ui_toast(msg);
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_TAP);
    }
    /* Internal RAM's largest free block is ~7 KB on this board, so an 8 KB stack
     * cannot come from there: allocate it in PSRAM or the sync never starts. */
    if (xTaskCreateWithCaps(sync_task, "recsync", 12288, NULL, 4, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        s_syncing = false;
        if (s_status) {
            lv_label_set_text(s_status, "no memory for the sync task");
        }
    }
}

static void sync_all_cb(lv_event_t *e)
{
    (void)e;
    app_recorder_sync_all();
}

static void dialog_close(lv_obj_t *dlg)
{
    if (dlg && lv_obj_is_valid(dlg)) {
        lv_obj_delete(dlg);
    }
    if (dlg == s_dlg) {
        s_dlg = NULL;
    }
}

void app_recorder_confirm_clear(void);

static void confirm_yes_cb(lv_event_t *e)
{
    dialog_close((lv_obj_t *)lv_event_get_user_data(e));
    wd_rec_t rs[WD_REC_MAX];
    int n = wd_rec_list(rs, WD_REC_MAX);
    for (int i = 0; i < n; i++) {
        wd_rec_delete(rs[i].name);
    }
    if (g_settings.vibe_on) {
        wd_motor_play(WD_HAPTIC_DOUBLE);
    }
    app_recorder_rebuild();
    ui_toast(n ? "recordings deleted" : "nothing to delete");
}

static void confirm_no_cb(lv_event_t *e)
{
    dialog_close((lv_obj_t *)lv_event_get_user_data(e));
}

/* A destructive action gets a dialog, not a double tap: an armed chip that says
 * "Sure?" is easy to hit twice by accident and impossible to cancel. */
static void clear_all_cb(lv_event_t *e)
{
    (void)e;
    wd_rec_t rs[WD_REC_MAX];
    int n = wd_rec_list(rs, WD_REC_MAX);
    if (n == 0) {
        ui_toast("nothing to delete");
        return;
    }

    s_dlg = lv_obj_create(lv_layer_top());
    lv_obj_t *dlg = s_dlg;
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, 410, 502);
    lv_obj_set_pos(dlg, 0, 0);
    lv_obj_set_style_bg_color(dlg, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_70, 0);
    lv_obj_add_flag(dlg, LV_OBJ_FLAG_CLICKABLE);   /* swallow taps behind it */

    lv_obj_t *card = lv_obj_create(dlg);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 330, 220);
    lv_obj_center(card);
    lv_obj_set_style_radius(card, 28, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(card);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_FG), 0);
    lv_label_set_text(t, "Delete all?");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *s = lv_label_create(card);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s, lv_color_hex(C_DIM), 0);
    lv_label_set_text_fmt(s, "%d recording%s, cannot be undone", n, n == 1 ? "" : "s");
    lv_obj_align(s, LV_ALIGN_TOP_MID, 0, 60);

    lv_obj_t *no = lv_obj_create(card);
    lv_obj_remove_style_all(no);
    lv_obj_set_size(no, 124, 60);
    lv_obj_align(no, LV_ALIGN_BOTTOM_LEFT, 22, -22);
    lv_obj_set_style_radius(no, 30, 0);
    lv_obj_set_style_bg_color(no, lv_color_hex(0x24262B), 0);
    lv_obj_set_style_bg_opa(no, LV_OPA_COVER, 0);
    lv_obj_add_flag(no, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(no, confirm_no_cb, LV_EVENT_CLICKED, dlg);
    lv_obj_t *nl = lv_label_create(no);
    lv_obj_set_style_text_font(nl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(nl, lv_color_hex(C_FG), 0);
    lv_label_set_text(nl, "Cancel");
    lv_obj_center(nl);

    lv_obj_t *yes = lv_obj_create(card);
    lv_obj_remove_style_all(yes);
    lv_obj_set_size(yes, 124, 60);
    lv_obj_align(yes, LV_ALIGN_BOTTOM_RIGHT, -22, -22);
    lv_obj_set_style_radius(yes, 30, 0);
    lv_obj_set_style_bg_color(yes, lv_color_hex(C_RED), 0);
    lv_obj_set_style_bg_opa(yes, LV_OPA_COVER, 0);
    lv_obj_add_flag(yes, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(yes, confirm_yes_cb, LV_EVENT_CLICKED, dlg);
    lv_obj_t *yl = lv_label_create(yes);
    lv_obj_set_style_text_font(yl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(yl, lv_color_hex(0x000000), 0);
    lv_label_set_text(yl, "Delete");
    lv_obj_center(yl);
}

/* Callback user data must outlive the row. One strdup per row per rebuild leaked
 * on every refresh; these names are owned by the page instead. */
static char s_names[WD_REC_MAX][WD_REC_NAME_MAX];

static void row(lv_obj_t *p, int y, int idx, const wd_rec_t *r)
{
    char *nm = s_names[idx];
    memcpy(nm, r->name, WD_REC_NAME_MAX - 1);
    nm[WD_REC_NAME_MAX - 1] = '\0';
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, 354, 64);
    lv_obj_set_pos(c, 0, y);
    lv_obj_set_style_radius(c, 16, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);

    lv_obj_t *n = lv_label_create(c);
    lv_obj_set_style_text_font(n, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(n, lv_color_hex(C_FG), 0);
    lv_label_set_text(n, r->name);
    lv_obj_set_width(n, 200);
    lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(n, 14, 8);

    lv_obj_t *m = lv_label_create(c);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(m, lv_color_hex(r->sent ? C_OK : C_DIM), 0);
    lv_label_set_text_fmt(m, "%us%s", (unsigned)r->seconds, r->sent ? "  uploaded" : "");
    lv_obj_set_pos(m, 14, 36);

    lv_obj_t *play = lv_obj_create(c);
    lv_obj_remove_style_all(play);
    lv_obj_set_size(play, 48, 48);
    lv_obj_set_pos(play, 190, 8);
    lv_obj_set_style_radius(play, 14, 0);
    lv_obj_set_style_bg_color(play, lv_color_hex(0x24262B), 0);
    lv_obj_set_style_bg_opa(play, LV_OPA_COVER, 0);
    lv_obj_add_flag(play, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(play, play_cb, LV_EVENT_CLICKED, nm);
    lv_obj_t *pi = lv_label_create(play);
    lv_obj_set_style_text_font(pi, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(pi, lv_color_hex(C_ACC), 0);
    lv_label_set_text(pi, LV_SYMBOL_PLAY);
    lv_obj_center(pi);

    lv_obj_t *up = lv_obj_create(c);
    lv_obj_remove_style_all(up);
    lv_obj_set_size(up, 48, 48);
    lv_obj_set_pos(up, 242, 8);
    lv_obj_set_style_radius(up, 14, 0);
    lv_obj_set_style_bg_color(up, lv_color_hex(0x24262B), 0);
    lv_obj_set_style_bg_opa(up, LV_OPA_COVER, 0);
    lv_obj_add_flag(up, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(up, upload_cb, LV_EVENT_CLICKED, nm);
    lv_obj_t *ui_l = lv_label_create(up);
    lv_obj_set_style_text_font(ui_l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ui_l, lv_color_hex(r->sent ? C_OK : 0xB18CFF), 0);
    lv_label_set_text(ui_l, LV_SYMBOL_UPLOAD);
    lv_obj_center(ui_l);

    lv_obj_t *del = lv_obj_create(c);
    lv_obj_remove_style_all(del);
    lv_obj_set_size(del, 48, 48);
    lv_obj_set_pos(del, 294, 8);
    lv_obj_set_style_radius(del, 14, 0);
    lv_obj_set_style_bg_color(del, lv_color_hex(0x24262B), 0);
    lv_obj_set_style_bg_opa(del, LV_OPA_COVER, 0);
    lv_obj_add_flag(del, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(del, del_cb, LV_EVENT_CLICKED, nm);
    lv_obj_t *di = lv_label_create(del);
    lv_obj_set_style_text_font(di, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(di, lv_color_hex(C_RED), 0);
    lv_label_set_text(di, LV_SYMBOL_TRASH);
    lv_obj_center(di);
}

void app_recorder_rebuild(void)
{
    if (!s_list) {
        return;
    }
    sync_button();
    lv_obj_clean(s_list);
    wd_rec_t rs[WD_REC_MAX];
    int n = wd_rec_list(rs, WD_REC_MAX);
    if (n == 0) {
        lv_obj_t *l = lv_label_create(s_list);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
        lv_label_set_text(l, wd_rec_storage_ready() ? "no recordings yet" : "no sd card");
        lv_obj_set_pos(l, 0, 0);
        return;
    }
    int y = 0;
    for (int i = 0; i < n; i++) {
        row(s_list, y, i, &rs[i]);
        y += 72;
    }
    /* The list keeps its height and scrolls; resizing it to the content is what hid
     * the action bar once there were more notes than fit on screen. */
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
}

void app_recorder_confirm_clear(void)
{
    clear_all_cb(NULL);          /* console hook: build the dialog without a finger */
}

void app_recorder_create(lv_obj_t *parent)
{
    /* A dialog on lv_layer_top() outlives the page, so a page switch must not
     * leave it behind. */
    if (s_dlg && lv_obj_is_valid(s_dlg)) {
        lv_obj_delete(s_dlg);
        s_dlg = NULL;
    }
    cleanup_guard(parent, on_delete);
    s_page = parent;
    wd_rec_storage_init();

    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACC), 0);
    lv_label_set_text(t, "RECORDER");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 34);

    /* Both actions live in a bottom bar: at y=26 the header corners belong to the
     * glass radius, and a 44 px chip there is half under the black. y=430 is inside
     * the arc at this width. */
    lv_obj_t *clr = lv_obj_create(parent);
    lv_obj_remove_style_all(clr);
    lv_obj_set_size(clr, 160, 54);
    lv_obj_align(clr, LV_ALIGN_BOTTOM_LEFT, 34, -32);
    lv_obj_set_style_radius(clr, 22, 0);
    lv_obj_set_style_bg_color(clr, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(clr, LV_OPA_COVER, 0);
    lv_obj_add_flag(clr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *clr_l = lv_label_create(clr);
    lv_obj_set_style_text_font(clr_l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(clr_l, lv_color_hex(C_RED), 0);
    lv_label_set_text(clr_l, "Clear");
    lv_obj_center(clr_l);
    lv_obj_add_event_cb(clr, clear_all_cb, LV_EVENT_CLICKED, clr_l);

    lv_obj_t *syn = lv_obj_create(parent);
    lv_obj_remove_style_all(syn);
    lv_obj_set_size(syn, 160, 54);
    lv_obj_align(syn, LV_ALIGN_BOTTOM_RIGHT, -34, -32);
    lv_obj_set_style_radius(syn, 22, 0);
    lv_obj_set_style_bg_color(syn, lv_color_hex(C_TILE), 0);
    lv_obj_set_style_bg_opa(syn, LV_OPA_COVER, 0);
    lv_obj_add_flag(syn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *syn_l = lv_label_create(syn);
    lv_obj_set_style_text_font(syn_l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(syn_l, lv_color_hex(C_ACC), 0);
    lv_label_set_text(syn_l, "Sync");
    lv_obj_center(syn_l);
    s_sync_lbl = syn_l;
    lv_obj_add_event_cb(syn, sync_all_cb, LV_EVENT_CLICKED, NULL);

    s_big = lv_label_create(parent);
    lv_obj_set_style_text_font(s_big, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_big, lv_color_hex(C_FG), 0);
    lv_label_set_text(s_big, "--:--");
    lv_obj_align(s_big, LV_ALIGN_TOP_MID, 0, 62);

    s_status = lv_label_create(parent);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(C_DIM), 0);
    lv_label_set_text(s_status, "ready");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 122);
    lv_obj_set_width(s_status, 360);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);

    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 150, 60);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 152);
    lv_obj_set_style_radius(btn, 30, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(wd_rec_active() ? C_RED : C_ACC), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, rec_toggle_cb, LV_EVENT_CLICKED, NULL);
    s_btn = btn;
    s_btn_lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(s_btn_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_btn_lbl, lv_color_hex(0x000000), 0);
    s_btn_rec = wd_rec_active();
    lv_label_set_text(s_btn_lbl, s_btn_rec ? "Stop" : "Record");
    lv_obj_center(s_btn_lbl);

    s_list = lv_obj_create(parent);
    lv_obj_remove_style_all(s_list);
    /* Fixed height on purpose: sizing it to its content made it grow past the page
     * instead of scrolling, which is how Sync and Clear became unreachable. */
    lv_obj_set_size(s_list, 354, 186);      /* stop above the action bar */
    lv_obj_set_pos(s_list, 28, 222);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    app_recorder_rebuild();
    s_tick = lv_timer_create(tick_cb, 250, NULL);
}
