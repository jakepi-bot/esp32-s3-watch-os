#include <stdbool.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "watch_drivers.h"

static const char *TAG = "imu";
static i2c_master_dev_handle_t s_dev;

/* QST QMI8658A, register facts from the datasheet: WHO_AM_I 0x05, reset 0xB0 into
 * RESET (0x60) then wait 15 ms, CTRL1 0x40 (auto-increment, little-endian),
 * CTRL2 0x1D (+-4 g, 21 Hz low-power), CTRL7 0x01 (accelerometer only).
 * Data is AX_L 0x35 .. AZ_H 0x3A, and at +-4 g one g is 8192 counts. */
#define REG_WHO_AM_I 0x00
#define REG_CTRL1    0x02
#define REG_CTRL2    0x03
#define REG_CTRL7    0x08
#define REG_RESET    0x60
#define REG_AX_L     0x35

#define QMI_WHO_AM_I 0x05
#define QMI_LSB_PER_G 8192

static esp_err_t wr(uint8_t reg, uint8_t v)
{
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_dev, b, 2, 100);
}

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
}

bool wd_imu_init(i2c_master_bus_handle_t bus)
{
    if (!bus) {
        return false;
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = WD_IMU_ADDR,
        .scl_speed_hz = 400000,
    };
    if (s_dev == NULL && i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "add device failed");
        return false;
    }

    uint8_t who = 0;
    if (rd(REG_WHO_AM_I, &who, 1) != ESP_OK) {
        ESP_LOGW(TAG, "no answer at 0x%02X", WD_IMU_ADDR);
        return false;
    }
    if (who != QMI_WHO_AM_I) {
        ESP_LOGW(TAG, "0x%02X is not a QMI8658 (who=0x%02X)", WD_IMU_ADDR, who);
        return false;
    }

    wr(REG_RESET, 0xB0);
    vTaskDelay(pdMS_TO_TICKS(20));          /* datasheet: 15 ms boot */
    wr(REG_CTRL1, 0x40);
    wr(REG_CTRL2, 0x1D);
    wr(REG_CTRL7, 0x01);
    vTaskDelay(pdMS_TO_TICKS(50));          /* first sample out of the low-power cycle */

    int16_t mg[3];
    bool ok = wd_imu_read_mg(mg);
    ESP_LOGI(TAG, "QMI8658 at 0x%02X ok read=%d first=%d,%d,%d mg",
             WD_IMU_ADDR, (int)ok, mg[0], mg[1], mg[2]);
    return true;
}

bool wd_imu_read_mg(int16_t mg[3])
{
    if (!s_dev || !mg) {
        return false;
    }
    uint8_t b[6];
    if (rd(REG_AX_L, b, sizeof(b)) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        int16_t raw = (int16_t)((b[i * 2 + 1] << 8) | b[i * 2]);
        mg[i] = (int16_t)((int32_t)raw * 1000 / QMI_LSB_PER_G);
    }
    return true;
}
