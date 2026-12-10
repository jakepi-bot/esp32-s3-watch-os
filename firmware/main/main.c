#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "bsp/esp-bsp.h"
#include "esp_lcd_panel_io.h"
#include "esp_pm.h"
#include "esp_lcd_touch.h"
#include "esp_lvgl_port.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "lvgl.h"
#include "settings.h"
#include "svc_ancs.h"
#include "svc_audio.h"
#include "svc_conn.h"
#include "svc_notif.h"
#include "svc_rec.h"
#include "apps.h"
#include "svc_time.h"
#include "svc_steps.h"
#include "pwr_log.h"
#include "svc_alarm.h"
#include "ui.h"
#include "watch_drivers.h"

void console_start(void);

static const char *TAG = "watch-os";

/* Set from the console ("ui wake") so the bench can prove the panel timeout
 * without a finger on the glass. */
volatile bool g_wake_request;

/* Building a page costs more stack than app_main has left: calling ui_open_app()
 * straight from the power-key handler overflowed the main task. The LVGL task
 * already builds every page the finger opens, so hand it this one too. */
static const char *s_rec_toast;      /* handed to rec_page_async() */

static void rec_page_async(void *arg)
{
    (void)arg;
    if (!ui_app_showing(app_recorder_create)) {
        ui_open_app(app_recorder_create);
    } else {
        app_recorder_rebuild();      /* page already up: refresh its list and state */
    }
    if (s_rec_toast) {
        ui_toast(s_rec_toast);
    }
}
/* Set from the console ("pwr") to run the power-key handler without a finger; the
 * handler is otherwise only reachable through the AXP2101 IRQ. */
volatile bool g_pwr_request;

/* Panel timeout comes from settings: 0 = 5 s, 1 = 15 s, 2 = never. */
static uint32_t screen_timeout_ms(void)
{
    switch (g_settings.screen_to) {
    case 0:  return 5000;
    case 2:  return 0;          /* stay on */
    default: return 15000;
    }
}

static void apply_radio_settings(void)
{
    /* No automatic Wi-Fi at boot: bringing the radio up while the phone is connected
     * cost the BLE link a supervision timeout (0x208) at -77 dBm. Wi-Fi is switched on
     * from Settings, or by whatever needs it (uploads), and parked again after. */
    if (false && g_settings.wifi_on) {
        if (wd_conn_wifi_set_enabled(true) == ESP_OK && g_settings.wifi_ssid[0]) {
            char pw[WD_PASS_MAX] = {0};
            settings_get_wifi_password(pw, sizeof(pw));
            wd_conn_wifi_join(g_settings.wifi_ssid, pw);
            memset(pw, 0, sizeof(pw));
        }
    }
    wd_conn_bt_note(g_settings.bt_on);
    if (g_settings.bt_on) {
        wd_ancs_start();
    }
}

/* Start of an area down to an even coordinate, end up to an odd one - the SH8601
 * window requirement. Straight from the BSP's rounder_event_cb. */
static void round_area_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    uint16_t x1 = area->x1, x2 = area->x2, y1 = area->y1, y2 = area->y2;
    area->x1 = (x1 >> 1) << 1;
    area->y1 = (y1 >> 1) << 1;
    area->x2 = ((x2 >> 1) << 1) + 1;
    area->y2 = ((y2 >> 1) << 1) + 1;
}

static lv_display_t *display_bringup(void)
{
    lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    if (lvgl_port_init(&port) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl port init failed");
        return NULL;
    }

    /* The SH8601 talks QSPI and only accepts writes that start on an even
     * coordinate and end on an odd one. lvgl_port_add_disp does not do that rounding
     * for us, so an invalidated area with an odd x1 lands misaligned and every bright
     * pixel leaves a horizontal trail. The BSP fixes it with this callback on its own
     * display; this build makes its own display, so it must register it too. */
    bsp_display_config_t dcfg = {
        .max_transfer_sz = BSP_LCD_H_RES * 40 * 2,
    };
    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (bsp_display_new(&dcfg, &panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed");
        return NULL;
    }

    const lvgl_port_display_cfg_t d = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BSP_LCD_H_RES * 40,
        .monochrome = false,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .sw_rotate = true,
            .buff_dma = true,     /* internal DMA RAM: no per-flush bounce buffer */
            .swap_bytes = true,
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&d);
    if (!disp) {
        ESP_LOGE(TAG, "lvgl display add failed");
        return NULL;
    }

    lv_display_add_event_cb(disp, round_area_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(NULL, &tp) == ESP_OK && tp) {
        const lvgl_port_touch_cfg_t tcfg = { .disp = disp, .handle = tp };
        lvgl_port_add_touch(&tcfg);
    } else {
        ESP_LOGW(TAG, "touch init failed");
    }
    bsp_display_brightness_init();
    ESP_LOGI(TAG, "display %dx%d, dma buffer %d px", BSP_LCD_H_RES, BSP_LCD_V_RES,
             BSP_LCD_H_RES * 40);
    return disp;
}

/* Brightness 0 is not "off" on this panel: the SH8601 keeps scanning and LVGL keeps
 * re-rendering the face every 15 ms, so the display path never leaves the power
 * budget. Pausing the refresh timer is what actually idles it. */
static void panel_set_lit(bool lit, uint8_t brightness)
{
    bsp_display_brightness_set(lit ? brightness : 0);
    if (bsp_display_lock(100)) {
        lv_timer_t *rt = lv_display_get_refr_timer(NULL);
        if (rt) {
            if (lit) {
                lv_timer_resume(rt);
            } else {
                lv_timer_pause(rt);
            }
        }
        bsp_display_unlock();
    }
}

void app_main(void)
{
    /* Dynamic frequency scaling: the watch spends nearly all its life waiting, and
     * 240 MHz of idle CPU is wasted milliamps. Light sleep stays off - the BLE link
     * and the panel are too timing-sensitive to gamble on it here. */
    esp_pm_config_t pm = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 80,
        .light_sleep_enable = false,
    };
    esp_pm_configure(&pm);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    settings_load();

    /* Mount the card before the display and the radio claim their internal RAM. The
     * SDMMC driver needs DMA-capable internal memory, and a lazy mount on first use
     * fails with "allocate_dma_buf: not enough mem, err=0x101" once the LVGL draw
     * buffers and Wi-Fi are resident - after which the recorder reports "sd card not
     * mountable" for the rest of the boot and never records, lists or uploads. */
    if (wd_rec_storage_init() != ESP_OK) {
        ESP_LOGW(TAG, "sd not mounted at boot, retrying on first use");
    }

    /* Started here rather than after the radio: its REPL buffers come from internal
     * RAM, and once the display, LVGL and Wi-Fi are up the allocation fails and
     * ESP_ERROR_CHECK aborts the boot into a reset loop. */
    console_start();

    /* The BSP's own start helper hardcodes .buff_dma = false, so every SPI flush has
     * to allocate a temporary internal bounce buffer. With Wi-Fi up there is not
     * enough internal RAM left and the panel stops updating, so the display is
     * brought up here with a DMA-capable draw buffer instead. */
    lv_display_t *disp = display_bringup();
    if (!disp) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus && bsp_i2c_init() == ESP_OK) {
        bus = bsp_i2c_get_handle();
    }
    bool rtc_ok = wd_rtc_init(bus);
    bool pmu_ok = wd_pmu_init(bus);
    bool tp_ok = wd_touch_probe_init(bus);
    bool motor_ok = wd_motor_init();
    wd_motor_set_level(g_settings.vibe_pct);
    bool imu_ok = wd_imu_init(bus);
    ESP_LOGI(TAG, "drivers: rtc=%d pmu=%d touchprobe=%d motor=%d imu=%d",
             rtc_ok, pmu_ok, tp_ok, motor_ok, imu_ok);

    /* Nothing is played at boot: a 320 ms buzz on GPIO18 is not felt, and the pin
     * table lists no motor, so the 2.06 board has no vibration motor fitted. The
     * Settings row says so instead of pretending. */

    /* BOOT (GPIO0) is a way back to the clock from anywhere. It is a strapping pin,
     * so only poll it after boot and never drive it. */
    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << 0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn);
    bool btn_was_high = true;

    svc_time_init();
    wd_notif_init();
    svc_alarm_init();
    if (imu_ok) {
        svc_steps_start();
    }

    if (wd_conn_init() == ESP_OK) {
        apply_radio_settings();
    } else {
        ESP_LOGW(TAG, "connectivity init failed");
    }

    pwr_log_init();

    if (g_settings.vibe_on && motor_ok) {
        wd_motor_play(WD_HAPTIC_TAP);
    }

    bsp_display_lock(0);
    ui_start();
    ui_set_brightness(g_settings.brightness);
    bsp_display_unlock();

    uint32_t tick = 0;
    uint32_t sub = 0;
    bool screen_on = true;
    int16_t zbase = 0;
    int hits = 0;
    bool alarm_ui_up = false;
    uint32_t pwr_sub = 0;

    while (1) {
        /* Network time. Wi-Fi and a live phone link cannot share the radio, so sync
         * only when the phone is away, and retry every 30 minutes: the first pass that
         * qualifies is right after boot, which is when the clock needs it most. */
        static uint32_t ntp_next;
        /* In the first minute after boot, sync even with the phone attached: there is
         * no link to lose yet, and a watch that reconnects once is better than a watch
         * whose clock never gets set because the phone is always in range. After that
         * only sync when the phone is away - joining Wi-Fi drops a live BLE link. */
        bool boot_window = lv_tick_get() < 60000u;
        /* Retry a minute after a failure; once the clock is synced, six hours is
         * plenty. A fixed 30-minute timer meant one failed attempt right after boot
         * left the clock unset until the phone happened to wander off. */
        uint32_t ntp_interval = svc_time_last_sync() ? 6u * 3600u * 1000u : 60u * 1000u;
        if (!svc_time_ntp_busy() && (boot_window || !wd_ancs_connected()) &&
            lv_tick_elaps(ntp_next) > ntp_interval) {
            ntp_next = lv_tick_get();
            svc_time_sync_ntp();      /* joins Wi-Fi itself, on its own task */
        }

        /* Bench request (console "ui wake"): the panel state lives here, so a test
         * cannot fake a touch but it can ask for the same wake the IMU would do. */
        if (g_wake_request) {
            g_wake_request = false;
            if (!screen_on) {
                screen_on = true;
                zbase = 0;
                panel_set_lit(true, g_settings.brightness);
            }
            lv_display_trigger_activity(NULL);
        }
        /* 150 ms so a wrist move wakes the panel quickly; the one-second work below
         * is gated on sub instead of the loop period */
        pwr_log_tick(screen_on);

        vTaskDelay(pdMS_TO_TICKS(150));
        sub++;

        uint32_t idle = lv_display_get_inactive_time(NULL);
        /* A timeout of 5 s is right for a watch face and hostile in an app: reading
         * settings or a note should not black the panel mid-tap. Apps get at least
         * 30 s, and "off" still means off everywhere. */
        uint32_t to = screen_timeout_ms();
        if (to && strcmp(ui_view_name(), "face") != 0 && to < 30000) {
            to = 30000;
        }
        if (screen_on && to && idle > to) {
            screen_on = false;
            panel_set_lit(false, g_settings.brightness);
            ESP_LOGI(TAG, "screen off, idle %ums", (unsigned)idle);
        } else if (!screen_on) {
            bool touched = idle < 400;
            bool moved = false;
            int16_t mg[3];
            if (imu_ok && wd_imu_read_mg(mg)) {
                /* Wake sensitivity 0..100 maps to 1400..300 mg of z change. The old
                 * flat 350 mg woke on a twitch; two consecutive samples must exceed it
                 * so a single glitch cannot wake the panel either. */
                int thr = 1400 - 11 * (int)g_settings.wake_sens;
                if (zbase == 0) {
                    zbase = mg[2];
                    hits = 0;
                } else {
                    int d = mg[2] - zbase;
                    if (d > thr || -d > thr) {
                        if (++hits >= 2) {
                            moved = true;
                        }
                    } else {
                        hits = 0;
                        zbase = (int16_t)(((int)zbase * 7 + mg[2]) / 8);  /* follow slow drift */
                    }
                }
            }
            if (touched || moved) {
                screen_on = true;
                zbase = 0;
                lv_display_trigger_activity(NULL);   /* idle clock starts again */
                panel_set_lit(true, g_settings.brightness);
                if (touched && bsp_display_lock(0)) {
                    /* Waking goes back to the face, and the tap that woke it is spent
                     * doing that. lv_indev_wait_release() makes LVGL drop this press,
                     * or the finger lands on whatever control was underneath and a
                     * sleeping watch changes a setting by itself. */
                    lv_indev_t *indev = lv_indev_active();
                    if (indev) {
                        lv_indev_wait_release(indev);
                    }
                    ui_go_home();
                    bsp_display_unlock();
                }
                ESP_LOGI(TAG, "screen on (%s)", touched ? "touch" : "motion");
            }
        }

        int btn = gpio_get_level(GPIO_NUM_0);
        if (btn_was_high && btn == 0) {
            if (svc_alarm_ringing()) {
                svc_alarm_stop();     /* the button is also the snooze-free dismiss */
            } else {
                if (!screen_on) {
                    /* A physical button is a wake gesture like any other. */
                    screen_on = true;
                    zbase = 0;
                    lv_display_trigger_activity(NULL);
                    panel_set_lit(true, g_settings.brightness);
                    ESP_LOGI(TAG, "screen on (button)");
                }
                if (bsp_display_lock(0)) {
                    ui_go_home();
                    bsp_display_unlock();
                }
            }
        }
        btn_was_high = (btn != 0);

        /* PWRKEY is an AXP2101 IRQ, not a GPIO: poll it at about twice a second,
         * which is fast enough to feel immediate without hammering the bus. It starts
         * and stops a voice note from any screen, including with the panel off. */
        if (++pwr_sub >= 4) {
            pwr_sub = 0;
            bool pwr_irq = (wd_pmu_pwrkey_poll() == 1);
            if (g_pwr_request) {
                g_pwr_request = false;
                pwr_irq = true;
            }
            if (pwr_irq) {
                if (wd_rec_active()) {
                    wd_rec_stop();
                } else if (wd_rec_start() != ESP_OK) {
                    if (bsp_display_lock(0)) {
                        ui_toast(wd_rec_last_error());
                        bsp_display_unlock();
                    }
                    continue;
                }
                bool rec = wd_rec_active();
                if (g_settings.vibe_on) {
                    wd_motor_play(rec ? WD_HAPTIC_TAP : WD_HAPTIC_DOUBLE);
                }
                /* Recording from the background is invisible: the press must put the
                 * recorder on screen, otherwise the watch looks like it did nothing.
                 * Wake without going home, or the page we just opened is replaced. */
                if (!screen_on) {
                    screen_on = true;
                    zbase = 0;
                    lv_display_trigger_activity(NULL);
                    panel_set_lit(true, g_settings.brightness);
                    ESP_LOGI(TAG, "screen on (power key)");
                }
                /* Every widget touched here is built by the LVGL task, not by app_main:
                 * both opening the page and refreshing it overflowed the main task. */
                if (bsp_display_lock(0)) {
                    s_rec_toast = rec ? "Recording" : "Note saved";
                    lv_async_call(rec_page_async, NULL);
                    bsp_display_unlock();
                }
                ESP_LOGI(TAG, "power key: %s", rec ? "recording" : "stopped");
            }
        }

        /* a notification arrived on the BLE task: buzz and refresh, on our thread */
        if (wd_notif_take_arrival()) {
            if (g_settings.vibe_on) {
                wd_motor_play(WD_HAPTIC_DOUBLE);
            }
            if (bsp_display_lock(0)) {
                ui_refresh_app();
                ui_notif_dot_refresh();   /* dot is correct before the panel even wakes */
                bsp_display_unlock();
            }
            ESP_LOGI(TAG, "notification: %d stored, %d unread",
                     wd_notif_count(), wd_notif_unread());
        }

        if (screen_on && bsp_display_lock(0)) {
            ui_tick();
            bsp_display_unlock();
        }

        if (sub % 7 == 0) {
            svc_alarm_poll();   /* once a second is plenty for a wall-clock alarm */
        }

        /* The overlay is the one piece of alarm UI main owns, so it is always built
         * and torn down under the display lock on this thread. */
        if (svc_alarm_ringing() != alarm_ui_up) {
            alarm_ui_up = svc_alarm_ringing();
            if (bsp_display_lock(0)) {
                if (alarm_ui_up) {
                    ui_alarm_show();
                    lv_display_trigger_activity(NULL);   /* wake the panel */
                } else {
                    ui_alarm_hide();
                }
                bsp_display_unlock();
            }
        }

        if (sub % 7 == 0 && ++tick % 15 == 0) {
            struct tm utc;
            bool ok = wd_rtc_read(&utc);
            ESP_LOGI(TAG, "idle=%" PRIu32 "ms screen=%d", lv_display_get_inactive_time(NULL),
                     (int)screen_on);
            ESP_LOGI(TAG, "up=%" PRIu32 "s rtc=%04d-%02d-%02dT%02d:%02d:%02dZ heap=%uKB rssi=%d ip=%s",
                     tick,
                     ok ? utc.tm_year + 1900 : 0, ok ? utc.tm_mon + 1 : 0,
                     ok ? utc.tm_mday : 0, ok ? utc.tm_hour : 0,
                     ok ? utc.tm_min : 0, ok ? utc.tm_sec : 0,
                     (unsigned)(esp_get_free_heap_size() / 1024),
                     wd_conn_wifi_rssi(), wd_conn_wifi_ip());
            /* Internal RAM is the scarce resource on this board: SDMMC, BLE and I2S
             * all need DMA-capable internal buffers, and each of them fails with a
             * different error when it runs out. Report it so the headroom is known
             * instead of inferred from whichever subsystem broke. */
            ESP_LOGI(TAG, "ram internal=%uKB largest=%uKB dma480=%uKB",
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024));
            ESP_LOGI(TAG, "renders=%" PRIu32 " view=%s notif=%d",
                     ui_render_count(), ui_view_name(), wd_notif_count());
        }
    }
}
