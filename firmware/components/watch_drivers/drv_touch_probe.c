#include <string.h>
#include "esp_log.h"
#include "watch_drivers.h"

/* Deliberately independent of the BSP touch driver: raw reads of the FT6x36-class
 * register map (TD_STATUS + point 1) so touch can be verified straight off the bus. */
static const char *TAG = "touchprobe";
static i2c_master_dev_handle_t s_dev;

bool wd_touch_probe_init(i2c_master_bus_handle_t bus)
{
    if (!bus) {
        return false;
    }
    if (s_dev) {
        return true;
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = WD_TOUCH_ADDR,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "add device failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

int wd_touch_probe(int *x, int *y)
{
    if (!s_dev) {
        return -1;
    }
    uint8_t reg = 0x02;                 /* TD_STATUS */
    uint8_t b[5] = {0};
    if (i2c_master_transmit_receive(s_dev, &reg, 1, b, sizeof(b), 100) != ESP_OK) {
        return -1;
    }
    int points = b[0] & 0x0F;
    if (x && y) {
        *x = ((b[1] & 0x0F) << 8) | b[2];
        *y = ((b[3] & 0x0F) << 8) | b[4];
    }
    return points;
}
