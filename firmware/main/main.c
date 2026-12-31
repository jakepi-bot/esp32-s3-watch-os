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
#include "svc_night.h"
#include "svc_notif.h"
#include "svc_sleep.h"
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

/* The panel state lives in this loop and nowhere else, so the console reads it
 * here rather than guessing from brightness or from idle time. */
volatile bool g_screen_on = true;
volatile bool g_sleep_request;
volatile int g_boot_count;   /* boots since the counter was first written, in NVS */
volatile int g_reset_code;   /* esp_reset_reason(): the only way to tell a real reset
                              * from the full redraw that follows SLPOUT */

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

/* Kept for SLPIN/SLPOUT: the BSP exposes no panel sleep path. */
static esp_lcd_panel_io_handle_t s_panel_io;
static esp_lcd_panel_handle_t s_panel;   /* full re-init needs the panel ops */
volatile bool g_panel_asleep;

/* The ELVDD/ELVSS boost converter that drives the emitters is its own chip, and
 * SLPIN does not touch it. Two independent owners measured this exact board
 * still burning ~30 mA through the boost with the panel "asleep" until its
 * enable line - GPIO13, absent from the vendor BSP - is driven low. The panel
 * driver keeps register state across the cut, so SLPOUT alone still wakes it.
 * If this board revision turns out to wire 13 to something else, `boost off`
 * returns to always-on without a reflash. */
volatile bool g_boost_gate = true;   /* gate the boost rail with the panel */
#define LCD_BOOST_EN (GPIO_NUM_13)
static bool s_boost_owned;
static bool s_boost_cut;      /* the rail went down since the panel last worked */

static void boost_en(bool on)
{
    if (!g_boost_gate) {
        on = true;
    }
    if (!s_boost_owned) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << LCD_BOOST_EN,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&io);
        s_boost_owned = true;
    }
    gpio_set_level(LCD_BOOST_EN, on ? 1 : 0);
}

/* The LVGL draw buffers are DMA-capable internal RAM, and internal RAM is what the
 * microphone, the SDMMC driver and every task stack also need. At 40 rows the draw
 * buffers alone left the board with 655 bytes of DMA-capable heap, so I2S could not
 * allocate a 1 KB descriptor ring and the recorder reported "microphone unavailable"
 * for the whole boot. 16 rows is the smallest strip that still streams the panel
 * cleanly and buys back tens of kilobytes. */
#define DISP_BUF_ROWS 16

static esp_lcd_touch_handle_t s_tp;
static lv_indev_t *s_indev;   /* the pointer indev, for swallowing the waking press */

/* esp_lvgl_port's own reader wraps both touch calls in ESP_ERROR_CHECK, and the FT6146
 * shares its I2C bus with the PMU and the RTC. One transaction that loses that race -
 * which happens precisely when the panel wakes and everything reads its state at once -
 * called abort() and rebooted the watch. Input is never worth a panic: a failed read is
 * "no new data", and the next 30 ms tick tries again. */
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->state = LV_INDEV_STATE_RELEASED;
    if (!s_tp || esp_lcd_touch_read_data(s_tp) != ESP_OK) {
        return;
    }
    esp_lcd_touch_point_data_t pts[1] = { 0 };
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(s_tp, pts, &n, 1) != ESP_OK || n == 0) {
        return;
    }
    data->point.x = pts[0].x;
    data->point.y = pts[0].y;
    data->state = LV_INDEV_STATE_PRESSED;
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
        .max_transfer_sz = BSP_LCD_H_RES * DISP_BUF_ROWS * 2,
    };
    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    if (bsp_display_new(&dcfg, &panel, &io) != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed");
        return NULL;
    }
    s_panel_io = io;   /* kept for SLPIN/SLPOUT: the BSP exposes no sleep path */
    s_panel = panel;   /* and the panel itself, for re-init after a rail cut */

    const lvgl_port_display_cfg_t d = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BSP_LCD_H_RES * DISP_BUF_ROWS,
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
        s_tp = tp;
        const lvgl_port_touch_cfg_t tcfg = { .disp = disp, .handle = tp };
        lv_indev_t *indev = lvgl_port_add_touch(&tcfg);
        if (indev) {
            lv_indev_set_read_cb(indev, touch_read_cb);
            s_indev = indev;
        }
    } else {
        ESP_LOGW(TAG, "touch init failed");
    }
    bsp_display_brightness_init();
    ESP_LOGI(TAG, "display %dx%d, dma buffer %d px", BSP_LCD_H_RES, BSP_LCD_V_RES,
             BSP_LCD_H_RES * 40);
    return disp;
}

/* Brightness 0 is not "off" on this panel and neither is DISPOFF (0x28): both leave
 * the source driver's oscillator and scan running, which costs milliamps. SLPIN
 * (0x10) is the only state that stops them - the CO5300 datasheet puts it at ~135 uA
 * - and the BSP never sends it. It is sent here by hand, after the refresh timer is
 * paused and the last flush has had time to drain, so the panel is never asked to
 * scan a frame that will not arrive. */


static void panel_sleep(bool asleep)
{
    if (!s_panel_io || asleep == g_panel_asleep) {
        return;
    }
    if (asleep) {
        esp_lcd_panel_io_tx_param(s_panel_io, 0x10, NULL, 0);   /* SLPIN */
        vTaskDelay(pdMS_TO_TICKS(5));
        boost_en(false);   /* the boost rail is the 30 mA that SLPIN leaves on */
        s_boost_cut = g_boost_gate;
    } else {
        boost_en(true);    /* boost ramps before the driver needs ELVDD/ELVSS */
        if (s_boost_cut && s_panel) {
            /* The rail was down: do not gamble on the SH8601 keeping its registers
             * through a supply cut (the CO5300 variant reportedly does; ours was
             * never verified). Replay the whole bring-up - SWRESET, SLPOUT and the
             * vendor table live in the BSP init_cmds, ~100 ms of pure register
             * writes - and the wake stays correct whether or not state survived. */
            vTaskDelay(pdMS_TO_TICKS(20));
            esp_lcd_panel_reset(s_panel);
            esp_lcd_panel_init(s_panel);
            esp_lcd_panel_set_gap(s_panel, 0x16, 0);   /* BSP bringup order */
            s_boost_cut = false;
        } else {
            esp_lcd_panel_io_tx_param(s_panel_io, 0x11, NULL, 0);   /* SLPOUT */
            vTaskDelay(pdMS_TO_TICKS(120));                        /* datasheet: 120 ms */
        }
        /* Light the panel only once it holds a frame. SLPOUT leaves the driver
         * showing whatever it latched before SLPIN, and after a sleep that is not the
         * UI - sending DISPON here is the white flash on every wake, held for longer
         * than it looks because the brightness ramp then fades it up from 20 %. Paint
         * one full frame while the panel is still dark, then display it. */
        if (bsp_display_lock(300)) {
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            bsp_display_unlock();
        }
        esp_lcd_panel_io_tx_param(s_panel_io, 0x29, NULL, 0);   /* DISPON */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    g_panel_asleep = asleep;
}

/* While the panel is dark the indev timer is still reading the touch controller over
 * I2C thirty times a second for input nobody can see. Pause it and let the INT line
 * answer instead - it is one GPIO read, and the controller asserts it in monitor mode
 * the moment a finger lands. */
static void indev_timers(bool run)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) {
            continue;
        }
        lv_timer_t *t = lv_indev_get_read_timer(i);
        if (!t) {
            continue;
        }
        if (run) {
            lv_timer_resume(t);
        } else {
            lv_timer_pause(t);
        }
    }
}

static void panel_set_lit(bool lit, uint8_t brightness)
{
    /* The console reads these, so they are written where the state actually changes -
     * at the end of each path, not at the top of the loop, where a pass that woke the
     * panel leaves "screen on" next to a sleeping panel for a second. */
    if (!lit) {
        bsp_display_brightness_set(0);
        if (bsp_display_lock(100)) {
            lv_timer_t *rt = lv_display_get_refr_timer(NULL);
            if (rt) {
                lv_timer_pause(rt);
            }
            indev_timers(false);
            bsp_display_unlock();
        }
        /* one refresh period plus a flush: the last frame must land before SLPIN */
        vTaskDelay(pdMS_TO_TICKS(40));
        panel_sleep(true);
        /* The panel is dark, so nothing needs the link fast: let the radio sleep
         * between anchors. Waking flips it back below, before the first frame. */
        wd_ancs_set_power_saver(true);
        g_screen_on = false;
        return;
    }
    wd_ancs_set_power_saver(false);
    panel_sleep(false);
    /* Ramp instead of jumping: the AMOLED's inrush on a nearly-empty pack can sag
     * VSYS far enough to brown out the SoC, which presents as "waking restarts the
     * watch". Five steps over 100 ms is invisible and costs nothing. */
    for (int i = 1; i <= 5; i++) {
        bsp_display_brightness_set((uint8_t)((brightness * i) / 5));
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (bsp_display_lock(100)) {
        lv_timer_t *rt = lv_display_get_refr_timer(NULL);
        if (rt) {
            lv_timer_resume(rt);
        }
        indev_timers(true);
        /* nothing was drawn while the panel was dark; redraw it all now */
        lv_obj_invalidate(lv_screen_active());
        bsp_display_unlock();
    }
    g_screen_on = true;
}

/* A reboot takes the console with it, so the one fact worth keeping is written to the
 * card: how the last run ended and when this one started. A recording that ends with no
 * matching stop line is a crash, not a user stop, and reset= names the culprit. */
static const char *reset_name(int r)
{
    switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_EXT: return "ext";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    case ESP_RST_EFUSE: return "efuse";
    case ESP_RST_PWR_GLITCH: return "pwr_glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    default: return "unknown";
    }
}

static void boot_note(void)
{
    FILE *f = fopen("/sdcard/boot.log", "a");
    if (!f) {
        return;
    }
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d boot=%d reset=%s\n",
            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
            (int)g_boot_count, reset_name((int)g_reset_code));
    fclose(f);
}

/* Counted in NVS because the only question that matters when the screen flashes white
 * and the phone reconnects is "did it actually restart". esp_reset_reason says how the
 * previous run ended; this says how many times it has ended at all. */
static void boot_count_bump(void)
{
    nvs_handle_t h;
    uint32_t n = 0;
    if (nvs_open("sys", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "no nvs for the boot counter");
        return;
    }
    if (nvs_get_u32(h, "boots", &n) != ESP_OK) {
        n = 0;
    }
    n++;
    if (nvs_set_u32(h, "boots", n) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
    g_boot_count = (int)n;
    ESP_LOGW(TAG, "boot #%u, last reset reason %d", (unsigned)n, (int)g_reset_code);
}

void app_main(void)
{
    g_reset_code = (int)esp_reset_reason();
    /* Dynamic frequency scaling and light sleep: the watch spends nearly all its life
     * waiting, and the discharge trace showed the cost - screen off, Wi-Fi off, BLE
     * merely connected, 1.9 mV/min at 18 % (about 55 mA on a 300 mAh pack), a 5.5 hour
     * life. With light sleep off the CPU can only drop to 80 MHz and never stops
     * burning; the radio wakes it every connection interval for nothing.
     * svc_rec holds a NO_LIGHT_SLEEP lock while the microphone is running. */
    esp_pm_config_t pm = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 80,
        .light_sleep_enable = true,
    };
    esp_pm_configure(&pm);

    /* Audio capture must not be interrupted by a sleep of the CPU: the I2S DMA
     * refills on a deadline and the driver is not PM-aware. Held only while
     * recording, so it costs nothing when the watch is idle. */
    static esp_pm_lock_handle_t s_audio_lock;
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "audio", &s_audio_lock);

#define MEM_STAGE(name) do { \
        ESP_LOGI(TAG, "mem[%s] internal=%uKB largest=%uKB dma=%uKB", name, \
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), \
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024), \
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024)); \
    } while (0)

    MEM_STAGE("early");
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    settings_load();
    boot_count_bump();

    /* Mount the card before the display and the radio claim their internal RAM. The
     * SDMMC driver needs DMA-capable internal memory, and a lazy mount on first use
     * fails with "allocate_dma_buf: not enough mem, err=0x101" once the LVGL draw
     * buffers and Wi-Fi are resident - after which the recorder reports "sd card not
     * mountable" for the rest of the boot and never records, lists or uploads. */
    if (wd_rec_storage_init() != ESP_OK) {
        ESP_LOGW(TAG, "sd not mounted at boot, retrying on first use");
    } else {
        boot_note();
    }

    MEM_STAGE("after sd");

    /* Started here rather than after the radio: its REPL buffers come from internal
     * RAM, and once the display, LVGL and Wi-Fi are up the allocation fails and
     * ESP_ERROR_CHECK aborts the boot into a reset loop. */
    console_start();

    /* The BSP's own start helper hardcodes .buff_dma = false, so every SPI flush has
     * to allocate a temporary internal bounce buffer. With Wi-Fi up there is not
     * enough internal RAM left and the panel stops updating, so the display is
     * brought up here with a DMA-capable draw buffer instead. */
    MEM_STAGE("after console");
    lv_display_t *disp = display_bringup();
    MEM_STAGE("after display");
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
    /* The dark-screen wake path reads the touch INT line, and the BSP leaves the
     * controller in query mode where that line never moves. */
    bool tp_int_ok = tp_ok && wd_touch_set_int_mode();
    ESP_LOGI(TAG, "drivers: rtc=%d pmu=%d touchprobe=%d int=%d motor=%d imu=%d",
             rtc_ok, pmu_ok, tp_ok, tp_int_ok, motor_ok, imu_ok);
    /* Same reason as the boot line: a watch that comes up without its IMU cannot wake
     * on a wrist flick for the whole session, and that has to outlive the console. */
    {
        FILE *f = fopen("/sdcard/boot.log", "a");
        if (f) {
            fprintf(f, "  drivers rtc=%d pmu=%d touch=%d int=%d imu=%d\n",
                    rtc_ok, pmu_ok, tp_ok, tp_int_ok, imu_ok);
            fclose(f);
        }
    }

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
    svc_night_init();
    if (imu_ok) {
        svc_steps_start();
        svc_sleep_start();
    }

    MEM_STAGE("after drivers/radio");
    if (wd_conn_init() == ESP_OK) {
        apply_radio_settings();
    } else {
        ESP_LOGW(TAG, "connectivity init failed");
    }

    pwr_log_init();

    if (g_settings.vibe_on && motor_ok) {
        wd_motor_play(WD_HAPTIC_TAP);
    }

    MEM_STAGE("after conn");
    bsp_display_lock(0);
    ui_start();
    ui_set_brightness(g_settings.brightness);
    bsp_display_unlock();

    MEM_STAGE("after ui");
    uint32_t tick = 0;
    uint32_t sub = 0;
    bool screen_on = true;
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
                panel_set_lit(true, g_settings.brightness);
                ESP_LOGI(TAG, "screen on (bench)");
            }
            lv_display_trigger_activity(NULL);
        }
        /* 150 ms so a wrist move wakes the panel quickly; the one-second work below
         * is gated on sub instead of the loop period */
        pwr_log_tick(screen_on);

        /* The recording PM lock is owned by svc_rec now: toggling it from this loop
             * meant a stalled loop also stopped the thing that would release it. */

        /* Waking six times a second costs a few percent of an 80 MHz CPU forever,
         * and nothing here needs it while the panel is dark: the touch controller is
         * already asked by the LVGL indev timer, and the IMU by the step task. Half a
         * second still answers a tap well inside human tolerance. */
        vTaskDelay(pdMS_TO_TICKS(screen_on ? 150 : 500));
        sub++;

        bool night = svc_night_active();
        if (g_sleep_request) {
            g_sleep_request = false;
            if (screen_on) {
                screen_on = false;
                panel_set_lit(false, g_settings.brightness);
                ESP_LOGI(TAG, "screen off (bench)");
            }
        }
        /* Rolls its own one-minute epochs and self-gates on the clock, so it runs
         * on every pass whether or not sleep mode was ever pressed. */
        svc_sleep_poll();
        uint32_t idle = lv_display_get_inactive_time(NULL);
        /* A timeout of 5 s is right for a watch face and hostile in an app: reading
         * settings or a note should not black the panel mid-tap. Apps get at least
         * 30 s, and "off" still means off everywhere. */
        uint32_t to = screen_timeout_ms();
        if (to && strcmp(ui_view_name(), "face") != 0 && to < 30000) {
            to = 30000;
        }
        if (screen_on && night && svc_night_age_ms() >= 5000) {
            /* the message had its five seconds; now the glass goes dark */
            screen_on = false;
            panel_set_lit(false, g_settings.brightness);
            ESP_LOGI(TAG, "screen off (sleep mode)");
        } else if (screen_on && to && idle > to) {
            screen_on = false;
            panel_set_lit(false, g_settings.brightness);
            ESP_LOGI(TAG, "screen off, idle %ums", (unsigned)idle);
        } else if (!screen_on && !night) {
            bool touched = idle < 400 || gpio_get_level(BSP_LCD_TOUCH_INT) == 0;
            /* Motion is judged by the sample task, which is already reading the
             * accelerometer 40 times a second: it sees every sample of a flick and
             * compares the whole vector, where this loop could only compare one axis
             * between 150 ms sleeps. Polling a flag also stops this loop from sending
             * its own I2C read every tick. */
            bool moved = imu_ok && wd_motion_wake_take();
            if (touched || moved) {
                screen_on = true;
                lv_display_trigger_activity(NULL);   /* idle clock starts again */
                panel_set_lit(true, g_settings.brightness);
                if (touched && bsp_display_lock(0)) {
                    /* The press that woke the watch is spent on the wake: without this
                     * the finger lands on whatever was under it and a sleeping watch
                     * changes a setting by itself. lv_indev_wait_release() drops the
                     * current press, so the next touch is the first real input.
                     *
                     * Waking resumes where the screen went dark. Leave the app running:
                     * a note or a recording should not be wiped out by the glass timing
                     * out, and coming back to the face throws away the reader's place. */
                    if (s_indev) {
                        lv_indev_wait_release(s_indev);
                    }
                    bsp_display_unlock();
                }
                ESP_LOGI(TAG, "screen on (%s)", touched ? "touch" : "motion");
            }
        }

        int btn = gpio_get_level(GPIO_NUM_0);
        if (btn_was_high && btn == 0) {
            if (svc_alarm_ringing()) {
                svc_alarm_stop();     /* the button is also the snooze-free dismiss */
            }
            if (svc_night_active()) {
                /* BOOT is the only way out of sleep mode, so it always gets the
                 * press: exiting doubles as the wake. */
                svc_night_exit();
                ESP_LOGI(TAG, "sleep mode off (button)");
            }
            {
                if (!screen_on) {
                    /* A physical button is a wake gesture like any other. */
                    screen_on = true;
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
            if (pwr_irq && svc_night_active()) {
                /* the power key is not a way to wake the watch in sleep mode, and a
                 * recording started there would be a buzz the wearer cannot see */
                ESP_LOGI(TAG, "power key ignored (sleep mode)");
            } else if (pwr_irq) {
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
                    if (svc_night_active()) {
                        /* the alarm ends the night: unmute, wake the glass, and let
                         * the wearer see what is ringing at them */
                        svc_night_exit();
                        screen_on = true;
                        panel_set_lit(true, g_settings.brightness);
                    }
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
            ESP_LOGI(TAG, "idle=%" PRIu32 "ms screen=%d boots=%d reset=%d",
                     lv_display_get_inactive_time(NULL), (int)screen_on,
                     (int)g_boot_count, (int)g_reset_code);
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