/* Serial console: the only way to drive the watch without fingers.
 *
 * Everything here is a test hook - it lets the bench inject notifications, switch
 * the radio, record, and upload while the device sits on the charger.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "bsp/esp-bsp.h"
#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_console.h"
#include "svc_alarm.h"
#include "svc_night.h"
#include "svc_sleep.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_private/pm_impl.h"
#include "sdkconfig.h"
#include "apps.h"
#include "settings.h"
#include "svc_ancs.h"
#include "svc_time.h"
#include "pwr_log.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
#include "svc_gatt.h"
#include "svc_conn.h"
#include "svc_notif.h"
#include "svc_rec.h"
#include "ui.h"
#include "watch_drivers.h"
#include "svc_steps.h"
#include "sdmmc_cmd.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "console";

extern volatile bool g_wake_request;   /* set by "ui wake", honoured by app_main */
extern volatile bool g_pwr_request;    /* set by "pwr", runs the power-key handler */

static void lock(void) { bsp_display_lock(0); }
static void unlock(void) { bsp_display_unlock(); }

static int cmd_alarm(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            g_settings.alarm_on = true;
        } else if (strcmp(argv[1], "off") == 0) {
            g_settings.alarm_on = false;
            if (svc_alarm_ringing()) {
                svc_alarm_stop();
            }
        } else if (strcmp(argv[1], "test") == 0) {
            svc_alarm_fire_now();
            printf("alarm ringing\n");
            return 0;
        } else if (strchr(argv[1], ':')) {
            int hh = 0, mm = 0;
            if (sscanf(argv[1], "%d:%d", &hh, &mm) == 2 && hh >= 0 && hh < 24 && mm >= 0 && mm < 60) {
                g_settings.alarm_hh = (uint8_t)hh;
                g_settings.alarm_mm = (uint8_t)mm;
            } else {
                printf("alarm hh:mm\n");
                return 0;
            }
        }
        settings_save();
    }
    printf("alarm %s %02u:%02u%s\n", g_settings.alarm_on ? "on" : "off",
           g_settings.alarm_hh, g_settings.alarm_mm,
           svc_alarm_ringing() ? " (ringing)" : "");
    return 0;
}

static int cmd_buzz(int argc, char **argv)
{
    if (argc >= 2) {
        int v = atoi(argv[1]);
        if (v < 0 || v > 100) {
            printf("buzz <0-100>\n");
            return 0;
        }
        g_settings.vibe_pct = (uint8_t)v;
        wd_motor_set_level((uint8_t)v);
        settings_save();
    }
    printf("vibe %u%%\n", g_settings.vibe_pct);
    if (argc >= 2) {
        wd_motor_play(WD_HAPTIC_DOUBLE);
    }
    return 0;
}

static int cmd_batt(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int ma = wd_pmu_batt_ma();
    printf("batt %d%% %d mV %s %s%s | regs %02x %02x %02x %02x %02x\n",
           wd_pmu_battery_pct(), wd_pmu_battery_mv(),
           ma == -9999 ? "current n/a" : "current",
           wd_pmu_charging() ? "charging" : "discharging",
           wd_pmu_vbus_in() ? " vbus" : "",
           wd_pmu_raw(0x00), wd_pmu_raw(0x34), wd_pmu_raw(0x35),
           wd_pmu_raw(0x36), wd_pmu_raw(0x37));
    return 0;
}

static int cmd_notif(int argc, char **argv)
{
    if (argc < 2) {
        printf("notif add <app> <title> [body] | notif clear | notif count\n");
        return 0;
    }
    if (strcmp(argv[1], "clear") == 0) {
        wd_notif_clear_all();
        lock(); ui_refresh_app(); unlock();
        printf("cleared\n");
        return 0;
    }
    if (strcmp(argv[1], "count") == 0) {
        printf("%d stored, %d unread\n", wd_notif_count(), wd_notif_unread());
        return 0;
    }
    if (strcmp(argv[1], "add") == 0 && argc >= 4) {
        static uint32_t uid = 100;
        const char *app = argv[2];
        const char *title = argv[3];
        const char *body = argc >= 5 ? argv[4] : "";
        wd_notif_add(uid++, NC_OTHER, app, title, body);
        if (g_settings.vibe_on) {
            wd_motor_play(WD_HAPTIC_DOUBLE);
        }
        lock(); ui_refresh_app(); unlock();
        printf("added\n");
        return 0;
    }
    printf("bad args\n");
    return 1;
}

/* Bench hook for the sleep tests: the panel timeout is 30 s, which is 30 s too long
 * for a suite that has to prove SLPIN entering and leaving. */
static int cmd_screen(int argc, char **argv)
{
    extern volatile bool g_screen_on, g_panel_asleep, g_sleep_request, g_wake_request;
    const char *what = argc > 1 ? argv[1] : "state";
    if (strcmp(what, "off") == 0) {
        g_sleep_request = true;
    } else if (strcmp(what, "on") == 0) {
        g_wake_request = true;
    }
    /* The request is consumed by the main loop, which may be asleep in light sleep;
     * wait for the state to land rather than reporting a stale flag. */
    bool want = strcmp(what, "on") == 0;
    if (strcmp(what, "on") == 0 || strcmp(what, "off") == 0) {
        for (int i = 0; i < 40 && (bool)g_screen_on != want; i++) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    printf("screen=%d slpin=%d\n", (int)g_screen_on, (int)g_panel_asleep);
    return 0;
}

/* One command that answers "why is it drawing current": the PM contract, what the
 * panel and touch think they are doing, the radio's state, and every active PM lock.
 * A leaked NO_LIGHT_SLEEP lock is invisible from anywhere else and costs ~50 mA. */
static int cmd_boost(int argc, char **argv)
{
    extern volatile bool g_boost_gate;
    if (argc > 1) {
        g_boost_gate = strcmp(argv[1], "off") != 0;   /* anything but "off" = on */
    }
    printf("boost gate %s (GPIO13 follows the panel sleep)\n",
           g_boost_gate ? "ON" : "OFF - rail always on");
    return 0;
}

static int cmd_phase(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "force") == 0) {
        int idx = atoi(argv[2]);
        if (idx < 0 || idx > 3) {
            printf("phase force: 0..3 (base pm80 btoff pm80+btoff)\n");
            return 0;
        }
        pwr_phase_force(idx);
        printf("phase forced -> %d\n", idx);
        return 0;
    }
    if (argc > 1) {
        int m = atoi(argv[1]);
        pwr_phase_arm(m);
        printf("phase rig %s: %d battery min per phase, 0=base 1=pm80 2=btoff 3=both\n",
               m ? "ARMED" : "disarmed", pwr_phase_min_per());
        return 0;
    }
    printf("phase: min_per=%d current=%d\n", pwr_phase_min_per(), pwr_phase_idx());
    return 0;
}

static int cmd_power(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    esp_pm_config_t c = {0};
    esp_pm_get_configuration(&c);
    extern volatile bool g_screen_on, g_panel_asleep;
    printf("pm: max=%dMHz min=%dMHz light_sleep=%d\n", c.max_freq_mhz, c.min_freq_mhz,
           (int)c.light_sleep_enable);
    int tm = wd_touch_power_mode();
    /* tp_int high means no finger: the wake path reads it while the panel is dark, so
     * a line stuck low is a screen that can never stay off and must be visible here. */
    int tp_int = gpio_get_level(BSP_LCD_TOUCH_INT);
    printf("panel: screen=%d slpin=%d touch=%s tp_int=%d adv=%dms ble=%s\n", (int)g_screen_on,
           (int)g_panel_asleep,
           tm < 0 ? "closed" : (tm == 0 ? "active" : tm == 1 ? "monitor" : tm == 3 ? "hibernate" : "standby"),
           tp_int, wd_ancs_adv_interval_ms(), wd_ancs_state_name());
    {
        int itvl = -1, lat = -1, to = -1;
        wd_ancs_link_params(&itvl, &lat, &to);
        printf("link: itvl=%dms lat=%d timeout=%dms\n", itvl, lat, to);
    }
    printf("locks:\n");
    esp_pm_dump_locks(stdout);
    return 0;
}

static int cmd_haptics(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            g_settings.vibe_on = true;
            settings_save();
        } else if (strcmp(argv[1], "off") == 0) {
            g_settings.vibe_on = false;
            settings_save();
        }
    }
    printf("haptics %s\n", g_settings.vibe_on ? "on" : "off");
    return 0;
}

static int cmd_vibe(int argc, char **argv)
{
    int p = argc > 1 ? atoi(argv[1]) : 0;
    wd_motor_play((wd_haptic_t)p);
    printf("haptic %d\n", p);
    return 0;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        printf("wifi scan|join <ssid> <pass>|off|on|status\n");
        return 0;
    }
    if (strcmp(argv[1], "rejoin") == 0) {
        if (!g_settings.wifi_ssid[0]) {
            printf("no saved network\n");
            return 1;
        }
        char pw[65];
        settings_get_wifi_password(pw, sizeof(pw));
        wd_conn_wifi_join(g_settings.wifi_ssid, pw);
        printf("rejoining %s\n", g_settings.wifi_ssid);
        return 0;
    }
    if (strcmp(argv[1], "scan") == 0) {
        wd_conn_wifi_set_enabled(true);
        wd_conn_scan_start();
        for (int i = 0; i < 100 && wd_conn_scan_busy(); i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        wd_ap_t aps[WD_SCAN_MAX];
        int n = wd_conn_scan_results(aps, WD_SCAN_MAX);
        printf("%d networks\n", n);
        for (int i = 0; i < n; i++) {
            printf("  %-24.24s %4d dBm %s\n", aps[i].ssid, aps[i].rssi,
                   aps[i].auth ? "" : "open");
        }
        return 0;
    }
    if (strcmp(argv[1], "join") == 0 && argc >= 4) {
        esp_err_t e = wd_conn_wifi_join(argv[2], argv[3]);
        printf("join %s: %s\n", argv[2], esp_err_to_name(e));
        if (e == ESP_OK) {
            g_settings.wifi_on = true;   /* svc_conn saves the pair after GOT_IP */
            settings_save();
        }
        return 0;
    }
    if (strcmp(argv[1], "off") == 0) {
        g_settings.wifi_on = false;
        settings_save();
        wd_conn_wifi_set_enabled(false);
        return 0;
    }
    if (strcmp(argv[1], "on") == 0) {
        g_settings.wifi_on = true;
        settings_save();
        wd_conn_wifi_set_enabled(true);
        return 0;
    }
    printf("connected=%d ip=%s rssi=%d ssid=%s\n", wd_conn_wifi_connected(),
           wd_conn_wifi_ip(), wd_conn_wifi_rssi(), g_settings.wifi_ssid);
    printf("scan_busy=%d hold_ms=%d retries=%d reason=%d\n", wd_conn_scan_busy(),
           wd_conn_scan_hold_ms(), wd_conn_wifi_retries(), wd_conn_wifi_reason());
    static const char *names[] = {"idle", "connecting", "connected", "failed"};
    int st = (int)wd_conn_wifi_state();
    printf("state=%s text=\"%s\"\n", names[(st >= 0 && st <= 3) ? st : 0],
           wd_conn_wifi_state_text());
    return 0;
}

static int cmd_pmu(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "temp") == 0) {
        printf("temp_raw=%d temp_c10=%d\n", wd_pmu_temp_raw(), wd_pmu_temp_c10());
        return 0;
    }
    printf("pmu temp | pmu key (poll for a PWRKEY press)\n");
    return 1;
}

static int cmd_nvs(int argc, char **argv)
{
    (void)argc; (void)argv;
    nvs_stats_t st;
    esp_err_t err = nvs_get_stats(NULL, &st);
    if (err != ESP_OK) {
        printf("nvs stats failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("nvs used=%u free=%u total=%u namespaces=%u\n",
           (unsigned)st.used_entries, (unsigned)st.free_entries,
           (unsigned)st.total_entries, (unsigned)st.namespace_count);
    return 0;
}

static int cmd_cfg(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "dump") == 0) {
        /* What the running firmware holds right now. Compare across a reboot to
         * prove settings survive; one line per group so a diff is readable. */
        char tok[8] = "none";
        char tmp[64];
        if (settings_get_hermes_token(tmp, sizeof(tmp)) == ESP_OK) {
            snprintf(tok, sizeof(tok), "set");
        }
        printf("face=%u bright=%u h24=%u secs=%u vibe=%u vibeP=%u\n",
               g_settings.face, g_settings.brightness, g_settings.use_24h,
               g_settings.show_seconds, g_settings.vibe_on, g_settings.vibe_pct);
        printf("wifi=%u bt=%u tz=%d wakeS=%u scrTO=%u alarm=%u %02u:%02u\n",
               g_settings.wifi_on, g_settings.bt_on, g_settings.tz_offset_min,
               g_settings.wake_sens, g_settings.screen_to, g_settings.alarm_on,
               g_settings.alarm_hh, g_settings.alarm_mm);
        printf("ssid=\"%s\" token=%s url=%s\n",
               g_settings.wifi_ssid, tok, g_settings.hermes_url);
        return 0;
    }
    if (argc < 3) {
        printf("cfg bt|secs on|off | cfg dump\n");
        return 1;
    }
    bool on = strcmp(argv[2], "on") == 0;
    lock();
    if (strcmp(argv[1], "bt") == 0) {
        app_settings_apply_bt(on);
    } else if (strcmp(argv[1], "secs") == 0) {
        g_settings.show_seconds = on;
        settings_save();
        app_settings_rebuild();
    } else {
        unlock();
        return 1;
    }
    if (argc > 3 && strcmp(argv[3], "dump") == 0) {
        ui_dump();
    }
    unlock();
    printf("ok\n");
    return 0;
}

static int cmd_bt(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "state";
    if (strcmp(what, "clear") == 0) {
        wd_ancs_clear_bonds();
        printf("bonds cleared\n");
        return 0;
    }
    if (strcmp(what, "state") == 0) {
        printf("state=%s connected=%d received=%d\n", wd_ancs_state_name(),
               wd_ancs_connected(), wd_ancs_received());
        return 0;
    }
    if (strcmp(what, "on") == 0) {
        g_settings.bt_on = true;
        settings_save();
        wd_conn_bt_set_enabled(true);
        printf("ancs=%d\n", wd_ancs_start());
        return 0;
    }
    if (strcmp(what, "off") == 0) {
        g_settings.bt_on = false;
        settings_save();
        wd_conn_bt_set_enabled(false);
        return 0;
    }
    if (strcmp(what, "pair") == 0) {
        printf("pair=%d state=%s\n", wd_ancs_pair_now(), wd_ancs_state_name());
        return 0;
    }
    if (strcmp(what, "forget") == 0) {
        wd_ancs_forget_peer();
        printf("peer forgotten\n");
        return 0;
    }
    if (strcmp(what, "gatt") == 0) {
        char line[140];
        wd_gatt_dump(line, sizeof(line));
        printf("%s\n", line);
        return 0;
    }
    if (strcmp(what, "adv") == 0) {
        char adv[80] = "", rsp[80] = "";
        wd_ancs_adv_hex(adv, sizeof(adv), rsp, sizeof(rsp));
        printf("adv_active=%d bonded=%d name=%s\nadv=%s\nrsp=%s\n",
               wd_ancs_adv_active(), wd_ancs_bonded(), wd_ancs_local_name(), adv, rsp);
        return 0;
    }
    if (strcmp(what, "log") == 0) {
        static char buf[4096];
        wd_ancs_evlog_dump(buf, sizeof(buf));
        printf("%s", buf[0] ? buf : "(no events)\n");
        return 0;
    }
    printf("bt state|on|off|pair|forget|adv|gatt|log\n");
    return 1;
}

static int cmd_rec(int argc, char **argv)
{
    if (argc < 2) {
        printf("rec start|stop|list|upload <name>|del <name>\n");
        return 0;
    }
    if (strcmp(argv[1], "start") == 0) {
        printf("start: %s\n", esp_err_to_name(wd_rec_start()));
        return 0;
    }
    if (strcmp(argv[1], "stop") == 0) {
        wd_rec_stop();
        printf("stopped\n");
        return 0;
    }
    if (strcmp(argv[1], "list") == 0) {
        wd_rec_storage_init();
        printf("storage=%d err=%s\n", wd_rec_storage_ready(), wd_rec_last_error());
        wd_rec_t rs[WD_REC_MAX];
        int n = wd_rec_list(rs, WD_REC_MAX);
        printf("%d files (storage=%d)\n", n, wd_rec_storage_ready());
        for (int i = 0; i < n; i++) {
            printf("  %-28.28s %6u B %4us%s\n", rs[i].name, (unsigned)rs[i].bytes,
                   (unsigned)rs[i].seconds, rs[i].sent ? " sent" : "");
        }
        return 0;
    }
    if (strcmp(argv[1], "ping") == 0) {
        printf("ping=%d (%s)\n", wd_rec_ping(), wd_rec_last_error());
        return 0;
    }
    if (strcmp(argv[1], "play") == 0 && argc >= 3) {
        printf("play=%d\n", wd_rec_play(argv[2]));
        return 0;
    }
    if (strcmp(argv[1], "stats") == 0 && argc >= 3) {
        uint32_t peak = 0, samples = 0, secs = 0;
        double rms = 0;
        if (!wd_rec_stats(argv[2], &peak, &rms, &samples, &secs)) {
            printf("no such file (%s)\n", wd_rec_last_error());
            return 1;
        }
        printf("%s: %u samples %us peak %u (%.1f%%) rms %.1f\n", argv[2],
               (unsigned)samples, (unsigned)secs, (unsigned)peak,
               peak * 100.0 / 32768.0, rms);
        return 0;
    }
    if (strcmp(argv[1], "upload") == 0 && argc >= 3) {
        wd_up_result_t r = wd_rec_upload(argv[2]);
        printf("upload=%d (%s)\n", (int)r, wd_rec_last_error());
        return 0;
    }
    if (strcmp(argv[1], "del") == 0 && argc >= 3) {
        printf("deleted=%d\n", wd_rec_delete(argv[2]));
        return 0;
    }
    printf("bad args\n");
    return 1;
}

static void calc_open(lv_obj_t *parent)
{
    (void)app_calc_create(parent);
}

/* Captures straight from the ES7210 and reports level: proves the mic path without
 * needing a card or an endpoint. */
static int cmd_mic(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 3;
    if (secs < 1) {
        secs = 1;
    }
    if (secs > 10) {
        secs = 10;
    }
    if (!wd_rec_mic_selftest(secs)) {
        printf("mic failed: %s\n", wd_rec_last_error());
        return 1;
    }
    return 0;
}

static int cmd_shot(int argc, char **argv);

static void calc_entry(lv_obj_t *p)
{
    (void)app_calc_create(p);
}

static int cmd_ui(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "face";
    lock();
    if (strcmp(what, "sheet") == 0) {
        /* a mid grey keeps the camera from blooming, so the glass outline can be
         * measured off a photograph */
        uint32_t rgb = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 16) : 0x606060;
        ui_sheet(rgb, true);
        unlock();
        vTaskDelay(pdMS_TO_TICKS(argc > 3 ? (uint32_t)atoi(argv[3]) * 1000 : 10000));
        lock();
        ui_sheet(rgb, false);
        printf("sheet off\n");
    } else if (strcmp(what, "audit") == 0) {
        static char buf[2048];
        int bad = ui_audit_corners(buf, sizeof(buf));
        printf("%s", buf);
        (void)bad;
    } else if (strcmp(what, "white") == 0) {
        ui_white(true);
        unlock();   /* holding the LVGL lock across the delay would stop the paint */
        vTaskDelay(pdMS_TO_TICKS(argc > 2 ? (uint32_t)atoi(argv[2]) * 1000 : 8000));
        lock();
        ui_white(false);
        printf("white off\n");
    } else if (strcmp(what, "pass") == 0) {
        app_settings_preset_pass(argc > 2 ? argv[2] : "TESTNET");
        ui_open_app(app_settings_create);
    } else if (strcmp(what, "link") == 0) {
        app_settings_preset_link(argc > 2 ? argv[2] : "TESTNET");
        ui_open_app(app_settings_create);
    } else if (strcmp(what, "launcher") == 0) {
        ui_back();
    } else if (strcmp(what, "notif") == 0) {
        ui_open_app(app_notif_create);
    } else if (strcmp(what, "alarm") == 0) {
        ui_open_app(app_alarm_create);
    } else if (strcmp(what, "dot") == 0) {
        ui_notif_dot_debug();
    } else if (strcmp(what, "confirm") == 0) {
        app_recorder_confirm_clear();
    } else if (strcmp(what, "sync") == 0) {
        app_recorder_sync_all();     /* exercises the Sync chip's task from the console */
    } else if (strcmp(what, "targets") == 0) {
        static char buf[2048];
        int bad = ui_audit_targets(buf, sizeof(buf));
        printf("%s%d small targets\n", buf, bad);
    } else if (strcmp(what, "settings") == 0) {
        ui_open_app(app_settings_create);
    } else if (strcmp(what, "rec") == 0) {
        ui_open_app(app_recorder_create);
    } else if (strcmp(what, "timer") == 0) {
        ui_open_app(app_timer_create);
    } else if (strcmp(what, "steps") == 0) {
        ui_open_app(app_steps_create);
    } else if (strcmp(what, "sleep") == 0) {
        ui_open_app(app_sleep_create);
    } else if (strcmp(what, "sw") == 0) {
        ui_open_app(app_stopwatch_create);
    } else if (strcmp(what, "calc") == 0) {
        ui_open_app(calc_entry);
    } else if (strcmp(what, "sw") == 0) {
        ui_open_app(app_stopwatch_create);
    } else if (strcmp(what, "calc") == 0) {
        ui_open_app(calc_open);
    } else if (strcmp(what, "wake") == 0) {
        g_wake_request = true;      /* fires at the top of the next main-loop pass */
    } else if (strcmp(what, "scroll") == 0) {
        ui_scroll_to(argc > 2 ? atoi(argv[2]) : 0);
    } else if (strcmp(what, "dump") == 0) {
        ui_dump();
    } else if (strcmp(what, "face") == 0 && argc > 2) {
        /* mounting the face twice is the regression case: hands must follow the
         * clock, not stay at the 12:00 seed from create() */
        ui_set_face(atoi(argv[2]), false);
        ui_refresh_app();
    } else if (strcmp(what, "power") == 0) {
        ui_open_app(app_power_create);
    } else {
        ui_back();
        ui_back();
    }
    /* "ui settings scroll 260 dump" - open, position and report in one session,
     * which is the only way the view is guaranteed to still be open */
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "scroll") == 0 && i + 1 < argc) {
            ui_scroll_to(atoi(argv[++i]));
        } else if (strcmp(argv[i], "dump") == 0) {
            ui_dump();
        } else if (strcmp(argv[i], "shot") == 0) {
            char *rows = (i + 1 < argc) ? argv[++i] : NULL;
            /* same console session as the page open: two sessions race and
             * sometimes capture whatever the UI fell back to */
            /* release the lock and give the UI task a few frames, otherwise the
             * snapshot is taken before anything has been drawn (all black) */
            unlock();
            vTaskDelay(pdMS_TO_TICKS(350));
            char *soft[] = {"shot", rows};
            cmd_shot(rows ? 2 : 1, soft);
            lock();
        }
    }
    unlock();
    printf("view=%s\n", ui_view_name());
    return 0;
}

/* The card carries the only evidence that outlives a reboot (boot.log, rec.log), and
 * reading it used to mean pulling the watch off the cable to get at the file system.
 * Path is relative to /sdcard and capped: this prints over a 115200 baud console. */
static int cmd_cat(int argc, char **argv)
{
    if (argc < 2) {
        printf("cat <file>: print a file from /sdcard\n");
        return 0;
    }
    char path[96];
    snprintf(path, sizeof(path), "/sdcard/%s", argv[1][0] == '/' ? argv[1] + 1 : argv[1]);
    FILE *f = fopen(path, "r");
    if (!f) {
        printf("no such file: %s\n", path);
        return 0;
    }
    /* Newest entries are what every question about these logs asks for - a battery
     * trace is read after the run, a reject log after the wear. Print the LAST 80
     * lines, not the first, which is what this loop did for weeks while everyone
     * reasonably assumed a tail. */
    int keep = 80;
    char (*ring)[128] = malloc((size_t)keep * sizeof(*ring));
    if (!ring) {
        fclose(f);
        printf("cat: no heap\n");
        return 0;
    }
    int n = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        snprintf(ring[n % keep], sizeof(*ring), "%s", line);
        n++;
    }
    fclose(f);
    for (int i = n > keep ? n - keep : 0; i < n; i++) {
        printf("%s", ring[i % keep]);
    }
    free(ring);
    printf("[end %s, %d lines]\n", path, n);
    return 0;
}

/* Per-task CPU time. pmstats says the CPU is awake half the night; this says who is
 * holding it. */
static int cmd_tasks(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char *buf = malloc(8192);
    if (!buf) {
        return 1;
    }
    vTaskGetRunTimeStats(buf);
    printf("%s\n", buf);
    free(buf);
    return 0;
}

/* Where the CPU actually spends its time, and whether light sleep is being entered at
 * all. A discharge slope says the watch is using 60-95 mA; only the mode residency says
 * which of the two things that could mean is true. */
static int cmd_pmstats(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    esp_pm_impl_dump_stats(stdout);
    return 0;
}

/* The card trace, summarised on the device: a day is 150 KB and the console would take
 * a quarter of an hour to print it, cut off halfway. */
static int cmd_pwrsum(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    pwr_log_summary();
    return 0;
}

/* Flick-to-wake without a wrist: `flick sim` injects the flag the sample task sets,
 * so the whole chain (detector -> main loop -> panel) is testable from the console. */
static int cmd_flick(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "stats") == 0) {
        if (argc > 2 && strcmp(argv[2], "reset") == 0) {
            wd_motion_wake_stats_reset();
            printf("flick stats reset\n");
            return 0;
        }
        uint32_t samp, fire, arm, rq, rw, rs, b4, b6, b8;
        int mx, last, walking;
        wd_motion_wake_stats(&samp, &fire, &arm, &rq, &rw, &rs, &b4, &b6, &b8, &mx, &last,
                             &walking);
        printf("flick stats: samp=%u fire=%u arm=%u rej(Q=%u W=%u S=%u) walking=%d\n",
               (unsigned)samp, (unsigned)fire, (unsigned)arm, (unsigned)rq, (unsigned)rw,
               (unsigned)rs, walking);
        printf("dv: max=%d last=%d  >400=%u >600=%u >800=%u\n", mx, last,
               (unsigned)b4, (unsigned)b6, (unsigned)b8);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "test") == 0) {
        int walk = 0, flick = 0, held = 0, wave = 0;
        wd_motion_wake_test(&walk, &flick, &held, &wave);
        /* the first stride of a walk is indistinguishable from a flick by construction,
         * so one wake at walk start is allowed and more is not */
        bool ok = (walk <= 1 && flick == 1 && held == 1 && wave == 0);
        printf("flick test: walk=%d flick=%d held=%d wave=%d (want <=1/1/1/0) -> %s\n",
               walk, flick, held, wave, ok ? "PASS" : "FAIL");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "sim") == 0) {
        int dv = argc > 2 ? atoi(argv[2]) : 0;
        wd_motion_wake_sim(dv);
        printf("flick: injected dv=%d\n", dv);
        return 0;
    }
    printf("flick: thr=%dmg peak=%dmg deg=%d\n", wd_motion_wake_threshold(),
           wd_motion_wake_peak(), wd_motion_wake_degrees());
    return 0;
}

static int cmd_pwrlog(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
        pwr_log_clear();
        return 0;
    }
    pwr_log_dump();
    return 0;
}

static int cmd_pm(int argc, char **argv)
{
    if (argc > 1) {
        /* Set the DFS ceiling for power A/B runs: 80 vs 160 vs 240, min and light sleep
         * untouched so exactly one variable moves. */
        int mhz = atoi(argv[1]);
        if (mhz != 80 && mhz != 160 && mhz != 240) {
            printf("pm: max freq must be 80, 160 or 240\n");
            return 0;
        }
        esp_pm_config_t cfg = {
            .max_freq_mhz = mhz,
            .min_freq_mhz = 80,
            .light_sleep_enable = true,
        };
        esp_err_t e = esp_pm_configure(&cfg);
        printf("pm max=%d MHz -> %s (cpu now %d MHz)\n", mhz, esp_err_to_name(e),
               (int)(esp_clk_cpu_freq() / 1000000));
        return 0;
    }
    printf("pm: cpu=%d MHz\n", (int)(esp_clk_cpu_freq() / 1000000));
    esp_pm_dump_locks(stdout);
    return 0;
}

static int cmd_sleep(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "sim") == 0) {
        svc_sleep_sim();
        printf("sleep: simulated night stored\n");
    } else if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
        svc_sleep_clear();
        printf("sleep: cleared\n");
    }
    char st[192];
    svc_sleep_status(st, sizeof(st));
    printf("sleep: %s\n", st);
    sleep_night_t n;
    if (svc_sleep_last(&n)) {
        printf("last: %ld bed %02u:%02u wake %02u:%02u asleep %u waso %u wakes %u eff %u%%\n",
               (long)n.date, (unsigned)(n.bed_m / 60), (unsigned)(n.bed_m % 60),
               (unsigned)(n.wake_m / 60), (unsigned)(n.wake_m % 60),
               (unsigned)n.asleep_m, (unsigned)n.waso_m, (unsigned)n.awakenings,
               (unsigned)n.eff_pct);
        uint8_t seg[8];
        int cnt = svc_sleep_segments(seg, 8);
        printf("seg[0..%d]:", cnt > 0 ? cnt - 1 : 0);
        for (int i = 0; i < cnt; i++) {
            printf(" %u", (unsigned)seg[i]);
        }
        printf("\n");
    } else {
        printf("last: none\n");
    }
    return 0;
}

static int cmd_night(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "on") == 0) {
        svc_night_enter();
    } else if (argc >= 2 && strcmp(argv[1], "off") == 0) {
        svc_night_exit();
    }
    extern volatile bool g_screen_on;
    printf("night: %s (age %lums) muted=%d screen=%d\n", svc_night_active() ? "on" : "off",
           (unsigned long)svc_night_age_ms(), (int)wd_motor_muted(), (int)g_screen_on);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("reboot: restarting\n");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
    return 0;
}

static int cmd_time(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "set") == 0) {
        time_t t = (time_t)strtoll(argv[2], NULL, 10);
        if (t < 1600000000) {
            printf("time: refusing %lld\n", (long long)t);
            return 1;
        }
        printf("time: %s\n", svc_time_set_epoch(t) ? "set" : "rtc write failed");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "sync") == 0) {
        svc_time_sync_ntp();
        printf("time: sync started\n");
        return 0;
    }
    struct tm lt;
    printf("time: rtc=%lld sys=%lld last_sync=%lld ntp_busy=%d\n",
           svc_time_epoch_utc(), (long long)time(NULL), (long long)svc_time_last_sync(),
           (int)svc_time_ntp_busy());
    if (svc_time_now(&lt)) {
        printf("time: local %02d:%02d:%02d\n", lt.tm_hour, lt.tm_min, lt.tm_sec);
    }
    return 0;
}

static int cmd_tim(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    ui_open_app(app_timer_create);
    app_timer_test(secs);
    printf("timer: %d s, running\n", secs < 1 ? 1 : secs);
    return 0;
}

static int cmd_pwr(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    g_pwr_request = true;
    return 0;
}

/* Dumps the live screen as hex-encoded RGB565 so the bench can see the real UI
 * without a camera. 411 KB, so this is a deliberate one-shot, not a stream. */
static int cmd_shot(int argc, char **argv)
{
    int max_rows = (argc > 1 && argv[1] && argv[1][0]) ? atoi(argv[1]) : 0;
    lock();
    lv_draw_buf_t *buf = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    unlock();
    if (!buf || !buf->data) {
        printf("ERR snapshot failed (heap %u)\n",
               (unsigned)(esp_get_free_heap_size() / 1024));
        return 1;
    }
    uint32_t w = buf->header.w;
    uint32_t h = buf->header.h;
    uint32_t stride = buf->header.stride;
    printf("SHOT %u %u %u\n", (unsigned)w, (unsigned)h, (unsigned)stride);
    const uint8_t *d = buf->data;
    if (max_rows > 0 && (uint32_t)max_rows < h) {
        h = (uint32_t)max_rows;   /* partial capture: tests only need a band */
    }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *px = d + (size_t)y * stride + (size_t)x * 2;
            printf("%02x%02x", px[1], px[0]);
        }
        printf("\n");
    }
    printf("ENDSHOT\n");
    lv_draw_buf_destroy(buf);
    return 0;
}

/* Why did the card not mount? Prints the mount error and the first bytes of sector 0,
 * which is where exFAT/FAT32 announce themselves. */
/* Which chips answer on the shared I2C bus? 0x34 AXP2101, 0x51 PCF85063, 0x38 touch,
 * 0x6B QMI8658, 0x18 ES8311, 0x40 ES7210. A silent 0x40 would explain the dead mic. */
static int cmd_i2c(int argc, char **argv)
{
    (void)argc; (void)argv;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) {
        printf("no i2c bus\n");
        return 1;
    }
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        i2c_master_dev_handle_t dev = NULL;
        i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
                                  .device_address = a, .scl_speed_hz = 100000};
        esp_err_t aerr = i2c_master_bus_add_device(bus, &dc, &dev);
        if (aerr != ESP_OK) {
            if (a == 0x08) {
                printf("add_device failed: %s\n", esp_err_to_name(aerr));
            }
            continue;
        }
        uint8_t reg = 0;
        uint8_t val = 0;
        if (i2c_master_transmit_receive(dev, &reg, 1, &val, 1, 60) == ESP_OK) {
            printf("  0x%02x ack (reg0=0x%02x)\n", a, val);
            found++;
        }
        i2c_master_bus_rm_device(dev);
    }
    printf("%d device(s) answered\n", found);
    return 0;
}

static int cmd_sd(int argc, char **argv)
{
    (void)argc; (void)argv;
    esp_err_t err = bsp_sdcard_mount();
    printf("mount=%s card=%p\n", esp_err_to_name(err), (void *)bsp_sdcard);
    if (!bsp_sdcard) {
        return 0;
    }
    uint8_t sec[512];
    esp_err_t r = sdmmc_read_sectors(bsp_sdcard, sec, 0, 1);
    printf("read=%s oem='%.8s' b3='%.8s' b54='%.8s'\n", esp_err_to_name(r),
           (char *)sec + 3, (char *)sec + 3, (char *)sec + 54);
    printf("bytes:");
    for (int i = 0; i < 12; i++) {
        printf(" %02x", sec[i]);
    }
    printf("\n");
    return 0;
}

/* ESP_RST_* by name: "panic" and "brownout" are the two that matter when a watch is
 * reported to have restarted by itself, and they have completely different fixes. */
static const char *reset_name(int r)
{
    switch (r) {
    case 1:  return "poweron";
    case 3:  return "sw";
    case 4:  return "panic";
    case 5:  return "int_wdt";
    case 6:  return "task_wdt";
    case 7:  return "wdt";
    case 8:  return "deepsleep";
    case 9:  return "brownout";
    case 10: return "sdio";
    case 11: return "usb";
    case 12: return "jtag";
    case 13: return "efuse";
    case 14: return "pwr_glitch";
    case 15: return "cpu_lockup";
    default: return "unknown";
    }
}

static int cmd_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("ble=%s connected=%d recv=%d adv=%dms\n", wd_ancs_state_name(), wd_ancs_connected(),
           wd_ancs_received(), wd_ancs_adv_interval_ms());
    printf("view=%s notif=%d unread=%d wifi=%d bt=%d ip=%s heap=%u\n",
           ui_view_name(), wd_notif_count(), wd_notif_unread(),
           wd_conn_wifi_enabled(), wd_conn_bt_enabled(), wd_conn_wifi_ip(),
           (unsigned)(esp_get_free_heap_size() / 1024));
    {
        extern volatile int g_reset_code, g_boot_count;
        printf("reset=%s boots=%d up=%llus\n", reset_name(g_reset_code), g_boot_count,
               (unsigned long long)(esp_timer_get_time() / 1000000));
    }
    printf("endpoint=%s\n", g_settings.hermes_url[0] ? g_settings.hermes_url : "(unset)");
    return 0;
}

static int cmd_set(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "url") == 0) {
        snprintf(g_settings.hermes_url, sizeof(g_settings.hermes_url), "%s", argv[2]);
        settings_save();
        printf("endpoint=%s\n", g_settings.hermes_url);
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "token") == 0) {
        settings_set_hermes_token(argv[2]);
        printf("token set\n");
        return 0;
    }
    /* the only way to tune this without a slider under the thumb: try a value, flick
     * a few times, read flick.log. Degrees are what the slider shows. */
    if (argc >= 3 && strcmp(argv[1], "sens") == 0) {
        int v = atoi(argv[2]);
        if (v < 0 || v > 100) {
            printf("sens 0..100\n");
            return 1;
        }
        g_settings.wake_sens = (uint8_t)v;
        settings_save();
        printf("wake_sens=%d -> %d deg (%d mg)\n", v, wd_motion_wake_degrees(),
               wd_motion_wake_threshold());
        return 0;
    }
    printf("set url <url> | set token <token> | set sens <0..100>\n");
    return 1;
}

/* steps: the daily count plus the live jolt, so a dead sensor is obvious */
static int cmd_steps(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "reset") == 0) {
        svc_steps_reset();
        printf("steps reset\n");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "week") == 0) {
        uint32_t v[7] = {0};
        int n = svc_steps_history(v, 7);
        printf("week:");
        for (int i = 0; i < n; i++) {
            printf(" %u", (unsigned)v[i]);
        }
        printf("\n");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "dump") == 0) {
        svc_steps_dump();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "dbg") == 0) {
        bool on = (argc > 2) ? (strcmp(argv[2], "on") == 0) : true;
        if (argc > 2 && strcmp(argv[2], "off") == 0) {
            on = false;
        }
        svc_steps_debug(on);
        printf("steps debug %s\n", on ? "on" : "off");
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "sim") == 0) {
        bool noise = (strcmp(argv[2], "noise") == 0);
        int n = (argc > 3) ? atoi(argv[3]) : 20;
        uint32_t got = svc_steps_simulate(n, noise);
        printf("sim %s %d -> counted %u (total %u)\n",
               noise ? "noise" : "steps", n, (unsigned)got, (unsigned)svc_steps_today());
        return 0;
    }
    int16_t mg[3] = {0};
    bool ok = wd_imu_read_mg(mg);
    printf("steps=%u delta=%d mg imu=%d raw=%d,%d,%d\n",
           (unsigned)svc_steps_today(), svc_steps_delta_mg(), (int)ok,
           mg[0], mg[1], mg[2]);
    return 0;
}

void console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "watch>";
    rc.max_cmdline_length = 160;
    /* lv_snapshot_take() recurses through the draw layer; the REPL default stack
     * overflows on it. */
    rc.task_stack_size = 12288;

    esp_console_cmd_t cmds[] = {
        {.command = "notif", .help = "notif add <app> <title> [body] | clear | count", .func = cmd_notif},
        {.command = "batt", .help = "battery level, voltage and current", .func = cmd_batt},
        {.command = "buzz", .help = "buzz [0-100] set strength and play a sample", .func = cmd_buzz},
        {.command = "alarm", .help = "alarm hh:mm | on | off | test", .func = cmd_alarm},
        {.command = "vibe", .help = "vibe <0 tap|1 double|2 long|3 triple>", .func = cmd_vibe},
        {.command = "haptics", .help = "haptics [on|off]: the vibration switch", .func = cmd_haptics},
        {.command = "wifi", .help = "wifi scan|join <ssid> <pass>|on|off|status", .func = cmd_wifi},
        { .command = "cfg", .help = "cfg bt|secs on|off | cfg dump", .func = cmd_cfg },
                { .command = "nvs", .help = "nvs partition usage", .func = cmd_nvs },
        { .command = "pmu", .help = "pmu temp | key", .func = cmd_pmu },
        {.command = "steps", .help = "steps [reset]", .func = cmd_steps},
        {.command = "pwr", .help = "pwr: run the power-key handler (bench)", .func = cmd_pwr},
        {.command = "tim", .help = "tim [sec]: start a timer (bench)", .func = cmd_tim},
        {.command = "time", .help = "time [set <epoch>|sync]: clock and sync state", .func = cmd_time},
        {.command = "reboot", .help = "reboot: restart the watch", .func = cmd_reboot},
        {.command = "pm", .help = "pm: cpu frequency and power locks", .func = cmd_pm},
        {.command = "pmstats", .help = "pmstats: time in each cpu mode and in light sleep", .func = cmd_pmstats},
        {.command = "tasks", .help = "tasks: per-task cpu time", .func = cmd_tasks},
        {.command = "power", .help = "power: pm locks, panel, touch and radio state", .func = cmd_power},
        {.command = "screen", .help = "screen on|off: panel sleep-in/out (bench)", .func = cmd_screen},
        {.command = "pwrlog", .help = "pwrlog [clear]: one-minute battery trace", .func = cmd_pwrlog},
        {.command = "boost", .help = "boost [on|off]: AMOLED rail gating kill-switch", .func = cmd_boost},
        {.command = "phase", .help = "phase [<min>|force <0-3>]: battery A/B rig", .func = cmd_phase},
        {.command = "pwrsum", .help = "pwrsum: the card trace summarised, mV/h per boot", .func = cmd_pwrsum},
        {.command = "cat", .help = "cat <file>: print a file from /sdcard", .func = cmd_cat},
        {.command = "flick", .help = "flick [sim <dv>]: motion-wake threshold and bench inject", .func = cmd_flick},
        {.command = "sleep", .help = "sleep [sim|clear]: last night and the tracker state", .func = cmd_sleep},
        {.command = "night", .help = "night on|off: sleep mode from the bench", .func = cmd_night},
    {.command = "bt", .help = "bt state|on|off|pair", .func = cmd_bt},
    {.command = "rec", .help = "rec start|stop|list|play <f>|stats <f>|upload <f>|del <f>", .func = cmd_rec},
        {.command = "ui", .help = "ui face [n]|launcher|notif|sleep|settings|rec|timer|sw|calc|power", .func = cmd_ui},
        {.command = "info", .help = "device state", .func = cmd_info},
        {.command = "set", .help = "set url <url> | set token <token> | set sens <n>", .func = cmd_set},
        {.command = "shot", .help = "dump the screen as hex rgb565", .func = cmd_shot},
        {.command = "sd", .help = "diagnose the sd card", .func = cmd_sd},
        {.command = "i2c", .help = "scan the i2c bus", .func = cmd_i2c},
        {.command = "mic", .help = "mic <secs>: capture and report level", .func = cmd_mic},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_register_help_command());

#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
#else
    esp_console_dev_uart_config_t hw = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&hw, &rc, &repl));
#endif
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
    ESP_LOGI(TAG, "console ready");
}
