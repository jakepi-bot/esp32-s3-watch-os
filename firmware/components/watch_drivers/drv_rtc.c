#include <stdbool.h>
#include <string.h>
#include "esp_log.h"
#include "watch_drivers.h"

static const char *TAG = "rtc";
static i2c_master_dev_handle_t s_dev;
static bool s_power_lost;

/* PCF85063A register map */
#define REG_CTRL1   0x00
#define REG_CTRL2   0x01
#define REG_SEC     0x04
#define REG_MIN     0x05
#define REG_HOUR    0x06
#define REG_DAY     0x07
#define REG_WDAY    0x08
#define REG_MONTH   0x09
#define REG_YEAR    0x0A

#define CTRL1_STOP  (1u << 5)   /* 1 = clock frozen */
#define CTRL1_12_24 (1u << 1)   /* 1 = 12h mode */
#define CTRL1_CAP   (1u << 0)   /* 0 = 7pF, 1 = 12.5pF */
#define CTRL2_COF   0x07        /* CLKOUT: 111 = off (on = 32.768kHz push-pull at POR) */
#define SEC_OS      (1u << 7)   /* oscillator stopped => time invalid */

static inline uint8_t bcd2dec(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
/* the shared I2C bus occasionally returns a torn byte; reject impossible BCD */
static inline bool bcd_ok(uint8_t v) { return (v & 0x0F) <= 9 && ((v >> 4) & 0x07) <= 9; }
static inline uint8_t dec2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
}

static esp_err_t wr(uint8_t reg, const uint8_t *buf, size_t len)
{
    uint8_t tmp[8];
    if (len + 1 > sizeof(tmp)) {
        return ESP_ERR_INVALID_SIZE;
    }
    tmp[0] = reg;
    memcpy(&tmp[1], buf, len);
    return i2c_master_transmit(s_dev, tmp, len + 1, 100);
}

bool wd_rtc_init(i2c_master_bus_handle_t bus)
{
    if (!bus) {
        return false;
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = WD_RTC_ADDR,
        .scl_speed_hz = 400000,
    };
    if (s_dev == NULL && i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "add device failed");
        return false;
    }

    uint8_t sec = 0, ctrl = 0;
    if (rd(REG_SEC, &sec, 1) != ESP_OK || rd(REG_CTRL1, &ctrl, 1) != ESP_OK) {
        ESP_LOGE(TAG, "no response at 0x%02X", WD_RTC_ADDR);
        return false;
    }
    s_power_lost = (sec & SEC_OS) != 0;

    if (ctrl & CTRL1_12_24) {           /* force 24h mode */
        ctrl &= ~CTRL1_12_24;
        wr(REG_CTRL1, &ctrl, 1);
    }

    /* CLKOUT is enabled at 32.768 kHz out of POR and is push-pull; it is unused here
     * and burns current, so set COF=111 while preserving the interrupt-enable bits. */
    uint8_t ctrl2 = 0;
    if (rd(REG_CTRL2, &ctrl2, 1) == ESP_OK && (ctrl2 & 0x07) != CTRL2_COF) {
        ctrl2 = (uint8_t)((ctrl2 & 0xF8) | CTRL2_COF);
        wr(REG_CTRL2, &ctrl2, 1);
    }
    uint8_t raw[11] = {0};
    if (rd(0x00, raw, sizeof(raw)) == ESP_OK) {
        ESP_LOGI(TAG, "raw 00-0A: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                 raw[0], raw[1], raw[2], raw[3], raw[4], raw[5],
                 raw[6], raw[7], raw[8], raw[9], raw[10]);
    }
    uint8_t c2 = 0;
    rd(REG_CTRL2, &c2, 1);
    ESP_LOGI(TAG, "PCF85063 at 0x%02X power_lost=%d sec=0x%02X ctrl2=0x%02X (clkout off)",
             WD_RTC_ADDR, s_power_lost, sec, c2);
    return true;
}

bool wd_rtc_power_lost(void) { return s_power_lost; }

bool wd_rtc_read(struct tm *out)
{
    uint8_t b[7];
    if (!out || rd(REG_SEC, b, sizeof(b)) != ESP_OK) {
        return false;
    }
    if (!bcd_ok(b[0] & 0x7F) || !bcd_ok(b[1] & 0x7F) || !bcd_ok(b[2] & 0x3F) ||
        !bcd_ok(b[3] & 0x3F) || !bcd_ok(b[5] & 0x1F) || !bcd_ok(b[6])) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->tm_sec  = bcd2dec(b[0] & 0x7F);
    out->tm_min  = bcd2dec(b[1] & 0x7F);
    out->tm_hour = bcd2dec(b[2] & 0x3F);   /* 24h mode */
    out->tm_mday = bcd2dec(b[3] & 0x3F);
    out->tm_mon  = bcd2dec(b[5] & 0x1F) - 1;
    out->tm_year = 100 + bcd2dec(b[6]);    /* 2000-based */
    out->tm_isdst = 0;
    return true;
}

bool wd_rtc_write(const struct tm *t)
{
    if (!t) {
        return false;
    }
    /* One burst write of 0x04..0x0A: touching this range freezes the counters for the
     * duration of the access, so all fields must move in a single transaction. */
    /* day-of-week: 0..6, PCF85063A expects 0=Sunday */
    int wday = (t->tm_wday < 0) ? 0 : t->tm_wday;
    uint8_t b[7] = {
        dec2bcd((uint8_t)t->tm_sec),
        dec2bcd((uint8_t)t->tm_min),
        dec2bcd((uint8_t)t->tm_hour),
        dec2bcd((uint8_t)t->tm_mday),
        dec2bcd((uint8_t)wday),
        dec2bcd((uint8_t)(t->tm_mon + 1)),
        dec2bcd((uint8_t)((t->tm_year >= 100) ? t->tm_year - 100 : t->tm_year)),
    };
    if (wr(REG_SEC, b, sizeof(b)) != ESP_OK) {
        return false;
    }
    s_power_lost = false;
    return true;
}
