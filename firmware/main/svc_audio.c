#include <string.h>
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "es7210_adc.h"
#include "es8311_codec.h"
#include "freertos/FreeRTOS.h"
#include "svc_audio.h"

static const char *TAG = "audio";

/* From the board's pin table: shared MCLK on 16, BCLK 41, LRCLK 45,
 * DSDIN 40 (to codecs), ASDOUT 42 (from the ADC), amp enable 46. */
#define PIN_MCLK  GPIO_NUM_16
#define PIN_BCLK  GPIO_NUM_41
#define PIN_WS    GPIO_NUM_45
#define PIN_DOUT  GPIO_NUM_40
#define PIN_DIN   GPIO_NUM_42
#define PIN_PA    GPIO_NUM_46

static i2s_chan_handle_t s_tx, s_rx;
/* The mic and the speaker get their own data interfaces, each holding only its own
 * I2S handle. With one shared interface, opening the mic reconfigured the TX channel
 * to four TDM slots as well - std mode cannot do that, and IDF panics (LoadProhibited)
 * inside i2s_channel_reconfig_std_slot instead of returning the error. That panic is
 * what rebooted the watch whenever a recording started. */
static const audio_codec_data_if_t *s_mic_data, *s_spk_data;
static bool s_tx_ready;
static const audio_codec_ctrl_if_t *s_mic_ctrl, *s_spk_ctrl;
static const audio_codec_if_t *s_mic_if, *s_spk_if;
static const audio_codec_gpio_if_t *s_gpio_if;
static esp_codec_dev_handle_t s_mic, s_spk;
static bool s_inited, s_mic_open, s_spk_open;

/* Every failure after the channel exists has to release it. A leaked channel does
 * not fail loudly later - it makes every subsequent attempt report "no available
 * channel found" until the watch is rebooted, which reads as a dead microphone. */
static void audio_drop_channels(void)
{
    if (s_rx) { i2s_del_channel(s_rx); s_rx = NULL; }
    if (s_tx) { i2s_del_channel(s_tx); s_tx = NULL; }
}
static uint32_t s_spk_rate;

/* the std and tdm gpio structs are distinct types with the same first members */
#define FILL_GPIO(g) do { \
        (g).mclk = PIN_MCLK; \
        (g).bclk = PIN_BCLK; \
        (g).ws = PIN_WS; \
        (g).dout = PIN_DOUT; \
        (g).din = PIN_DIN; \
    } while (0)

bool wd_audio_init(void)
{
    if (s_inited) {
        return true;
    }

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.auto_clear = true;

    /* capture: the ES7210 presents four TDM slots */
    i2s_tdm_config_t rx = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(WD_AUDIO_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
    };
    rx.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    rx.clk_cfg.bclk_div = 8;
    rx.slot_cfg.total_slot = WD_AUDIO_TDM_CH;
    FILL_GPIO(rx.gpio_cfg);
    rx.gpio_cfg.dout = I2S_GPIO_UNUSED;

    /* DMA descriptors come from internal DMA-capable RAM, and by the time someone
     * presses record that RAM is already carrying the panel's QSPI buffers, BLE and
     * (sometimes) Wi-Fi. A 4x128 ring does not always fit: allocation fails and the
     * microphone is simply unavailable for the rest of the boot. Walk down to
     * smaller rings instead of giving up, and release the channel on every failure -
     * leaking it is what turns one failed attempt into "no available channel found"
     * until the next reboot. */
    static const struct { uint8_t desc; uint16_t frame; } tries[] = {
        { 4, 128 }, { 2, 128 }, { 2, 64 }, { 1, 64 },
    };
    bool got_rx = false;
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        chan.dma_desc_num = tries[i].desc;
        chan.dma_frame_num = tries[i].frame;
        if (i2s_new_channel(&chan, &s_tx, &s_rx) != ESP_OK) {
            ESP_LOGE(TAG, "i2s_new_channel failed");
            return false;
        }
        if (i2s_channel_init_tdm_mode(s_rx, &rx) == ESP_OK) {
            got_rx = true;
            break;
        }
        ESP_LOGW(TAG, "rx tdm init failed at %ux%u (dma free %u, largest %u)",
                 tries[i].desc, tries[i].frame,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (s_rx) { i2s_del_channel(s_rx); s_rx = NULL; }
        if (s_tx) { i2s_del_channel(s_tx); s_tx = NULL; }
    }
    if (!got_rx) {
        ESP_LOGE(TAG, "no dma ring fits");
        return false;
    }

    /* The TX channel is created but NOT configured or enabled here: playback is the
     * only thing that needs it, and leaving it out of the mic path is what keeps a
     * recording from touching it. wd_audio_spk_open_at() brings it up on demand. */

    if (i2s_channel_enable(s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "rx enable failed");
        audio_drop_channels();
        return false;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .tx_handle = NULL,      /* capture only: nothing may touch TX from here */
        .rx_handle = s_rx,
    };
    s_mic_data = audio_codec_new_i2s_data(&i2s_cfg);
    if (!s_mic_data) {
        ESP_LOGE(TAG, "mic data if failed");
        audio_drop_channels();
        return false;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus && bsp_i2c_init() == ESP_OK) {
        bus = bsp_i2c_get_handle();
    }
    if (!bus) {
        ESP_LOGE(TAG, "no i2c bus");
        audio_drop_channels();
        return false;
    }

    audio_codec_i2c_cfg_t mic_i2c = {
        .port = BSP_I2C_NUM, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bus,
    };
    s_mic_ctrl = audio_codec_new_i2c_ctrl(&mic_i2c);
    es7210_codec_cfg_t mic_cfg = {
        .ctrl_if = s_mic_ctrl,
        .master_mode = false,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
        .mclk_src = ES7210_MCLK_FROM_PAD,
    };
    s_mic_if = s_mic_ctrl ? es7210_codec_new(&mic_cfg) : NULL;
    if (!s_mic_if) {
        ESP_LOGE(TAG, "es7210 if failed");
        audio_drop_channels();
        return false;
    }
    esp_codec_dev_cfg_t mic_dev = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = s_mic_if,
        .data_if = s_mic_data,
    };
    s_mic = esp_codec_dev_new(&mic_dev);

    audio_codec_i2c_cfg_t spk_i2c = {
        .port = BSP_I2C_NUM, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus,
    };
    s_spk_ctrl = audio_codec_new_i2c_ctrl(&spk_i2c);
    s_gpio_if = audio_codec_new_gpio();
    esp_codec_dev_hw_gain_t gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3};
    es8311_codec_cfg_t spk_cfg = {
        .ctrl_if = s_spk_ctrl,
        .gpio_if = s_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PIN_PA,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .digital_mic = false,
        .hw_gain = gain,
    };
    s_spk_if = s_spk_ctrl ? es8311_codec_new(&spk_cfg) : NULL;
    if (s_spk_if) {
        /* the speaker device itself is created on the first playback, once TX exists */
    }

    s_inited = s_mic != NULL;
    ESP_LOGI(TAG, "audio up: capture only, rx tdm %d ch @ %d Hz, mic=%p spk=%p (lazy)",
             WD_AUDIO_TDM_CH, WD_AUDIO_RATE, (void *)s_mic, (void *)s_spk);
    return s_inited;
}

bool wd_audio_ready(void) { return s_inited; }

bool wd_audio_mic_open(void)
{
    if (s_mic_open) {
        return true;
    }
    if (!wd_audio_init()) {
        return false;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = WD_AUDIO_RATE,
        .channel = WD_AUDIO_TDM_CH,
        .bits_per_sample = WD_AUDIO_BITS,
    };
    if (esp_codec_dev_open(s_mic, &fs) != ESP_OK) {
        ESP_LOGE(TAG, "mic open failed");
        return false;
    }
    esp_codec_dev_set_in_gain(s_mic, 30.0);
    s_mic_open = true;
    return true;
}

void wd_audio_mic_close(void)
{
    if (s_mic_open) {
        esp_codec_dev_close(s_mic);
        s_mic_open = false;
    }
}

/* Read straight off the I2S TDM channel, the way the stock firmware's
 * bsp_extra_i2s_read does. esp_codec_dev_read() returns nothing for this four-slot
 * capture stream even though the codec is configured and enabled. */
int wd_audio_read(void *buf, int bytes)
{
    if (!s_mic_open || !s_rx) {
        return 0;
    }
    size_t got = 0;
    esp_err_t err = i2s_channel_read(s_rx, buf, bytes, &got, pdMS_TO_TICKS(200));
    if (err != ESP_OK) {
        static int logged;
        if (logged++ < 3) {
            ESP_LOGW(TAG, "i2s read: %s", esp_err_to_name(err));
        }
        return 0;
    }
    return (int)got;
}

/* Playback path, brought up on demand. Nothing here runs while recording. */
static bool tx_ensure(void)
{
    if (s_tx_ready) {
        return true;
    }
    if (!s_tx) {
        return false;
    }
    i2s_std_config_t tx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(WD_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
    };
    tx.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    FILL_GPIO(tx.gpio_cfg);
    tx.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(s_tx, &tx) != ESP_OK) {
        ESP_LOGE(TAG, "tx init failed");
        return false;
    }
    if (i2s_channel_enable(s_tx) != ESP_OK) {
        ESP_LOGE(TAG, "tx enable failed");
        return false;
    }
    if (!s_spk_data) {
        audio_codec_i2s_cfg_t i2s_cfg = {
            .port = I2S_NUM_0,
            .tx_handle = s_tx,
            .rx_handle = NULL,      /* playback only */
        };
        s_spk_data = audio_codec_new_i2s_data(&i2s_cfg);
    }
    if (!s_spk_data || !s_spk_if) {
        return false;
    }
    if (!s_spk) {
        esp_codec_dev_cfg_t spk_dev = {
            .dev_type = ESP_CODEC_DEV_TYPE_OUT,
            .codec_if = s_spk_if,
            .data_if = s_spk_data,
        };
        s_spk = esp_codec_dev_new(&spk_dev);
    }
    s_tx_ready = (s_spk != NULL);
    return s_tx_ready;
}

bool wd_audio_spk_open_at(uint32_t rate)
{
    if (s_spk_open && s_spk_rate == rate) {
        return true;
    }
    if (s_spk_open) {
        esp_codec_dev_close(s_spk);
        s_spk_open = false;
    }
    if (!wd_audio_init() || !tx_ensure() || !s_spk) {
        return false;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = rate,
        .channel = WD_AUDIO_OUT_CH,
        .bits_per_sample = WD_AUDIO_BITS,
    };
    if (esp_codec_dev_open(s_spk, &fs) != ESP_OK) {
        return false;
    }
    esp_codec_dev_set_out_vol(s_spk, 80);
    s_spk_rate = rate;
    s_spk_open = true;
    return true;
}

bool wd_audio_spk_open(void)
{
    return wd_audio_spk_open_at(WD_AUDIO_RATE);
}

void wd_audio_spk_close(void)
{
    if (s_spk_open) {
        esp_codec_dev_close(s_spk);
        s_spk_open = false;
    }
}

int wd_audio_write(const void *buf, int bytes)
{
    if (!s_spk_open) {
        return 0;
    }
    return esp_codec_dev_write(s_spk, (void *)buf, bytes);
}
