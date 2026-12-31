#include <cstring>
#include "esp_log.h"
#include "esp_err.h"
#include "driver/i2c_master.h"

#include "watch_drivers.h"

#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

static const char *TAG = "pmu";
static XPowersPMU PMU;
static i2c_master_dev_handle_t s_dev;

static int pmu_read(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len)
{
    (void)devAddr;
    return (int)i2c_master_transmit_receive(s_dev, &regAddr, 1, data, len, 100);
}

static int pmu_write(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len)
{
    (void)devAddr;
    uint8_t buf[8];
    if (len + 1 > sizeof(buf)) {
        return -1;
    }
    buf[0] = regAddr;
    memcpy(&buf[1], data, len);
    return (int)i2c_master_transmit(s_dev, buf, len + 1, 100);
}

extern "C" bool wd_pmu_init(i2c_master_bus_handle_t bus)
{
    if (!bus) {
        return false;
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = WD_PMU_ADDR,
        .scl_speed_hz = 400000,
    };
    if (s_dev == nullptr && i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "add device failed");
        return false;
    }
    if (!PMU.begin(WD_PMU_ADDR, pmu_read, pmu_write)) {
        ESP_LOGE(TAG, "AXP2101 init failed");
        return false;
    }
    /* The cell is really ~150-200 mAh - the 400 mAh label is fiction, owners of
     * this board measured 100-200. The charger ships tuned for the label: 200 mA
     * constant current into a 125 mA termination, which for a cell this size
     * ends the charge while there is still room. The AXP2101's finest step,
     * 25 mA, is the right termination for it. */
    PMU.setChargerTerminationCurr(XPOWERS_AXP2101_CHG_ITERM_25MA);
    PMU.enableChargerTerminationLimit();

    /* keep the rails the board already needs; nothing to enable here yet */
    PMU.enableBattDetection();
    PMU.enableVbusVoltageMeasure();
    PMU.enableBattVoltageMeasure();
    /* Bit 4 of the ADC channel control. Without it 0x1C/0x1D hold zeros and the
     * conversion (22 + (7274-raw)/20) lands at ~385 C, which the sanitiser then
     * reports as -999.9 on screen. */
    PMU.enableTemperatureMeasure();
    ESP_LOGI(TAG, "AXP2101 ok, batt=%d%% %umV vbus=%d chg=%d",
             PMU.getBatteryPercent(), PMU.getBattVoltage(),
             (int)PMU.isVbusIn(), (int)PMU.isCharging());
    return true;
}

extern "C" int wd_pmu_battery_pct(void)
{
    if (!PMU.isBatteryConnect()) {
        return -1;
    }
    int p = PMU.getBatteryPercent();
    return (p < 0) ? -1 : p;
}

extern "C" int wd_pmu_battery_mv(void) { return (int)PMU.getBattVoltage(); }

/* AXP2101 battery current is 13-bit at 0.5 mA/LSB: regs 0x34/0x35 discharge,
 * 0x36/0x37 charge. Sign convention here is negative = draining. */
static int pmu_current_regs(uint8_t hi_reg, uint8_t lo_reg)
{
    uint8_t d[2] = {0, 0};
    if (!s_dev || i2c_master_transmit_receive(s_dev, &hi_reg, 1, &d[0], 1, 100) != ESP_OK ||
        i2c_master_transmit_receive(s_dev, &lo_reg, 1, &d[1], 1, 100) != ESP_OK) {
        return -9999;
    }
    int raw = ((d[0] & 0x1F) << 8) | d[1];
    return (int)(raw / 2);
}

static int pmu_raw_reg(uint8_t reg);
extern "C" int wd_pmu_raw(uint8_t reg) { return pmu_raw_reg(reg); }

/* The AXP2101 has no battery current ADC - XPowersLib implements
 * getBattDischargeCurrent() for the AXP192 and AXP202 only, and 0x34/0x35 is the
 * battery voltage ADC (it read 4116 mV where this used to report 2058 mA, i.e.
 * voltage/2). Charge current is the configured limit, not a measurement, so there
 * is no honest number to return here. -9999 = unknown. */
extern "C" int wd_pmu_batt_ma(void)
{
    return -9999;
}

static int pmu_current_regs_unused(uint8_t hi_reg, uint8_t lo_reg);
static int pmu_current_regs_unused(uint8_t hi_reg, uint8_t lo_reg)
{
    int dis = pmu_current_regs(0x34, 0x35);
    int chg = pmu_current_regs(0x36, 0x37);
    if (dis == -9999 && chg == -9999) {
        return -9999;
    }
    /* 0x36/0x37 reports the charge-current setpoint (300 mA) whether or not the
     * charger is running, so it cannot be trusted off the cable - gate on VBUS. */
    if (wd_pmu_vbus_in()) {
        return chg > 0 ? chg : 0;
    }
    return dis > 0 ? -dis : 0;
}
extern "C" bool wd_pmu_charging(void) { return PMU.isCharging(); }
/* XPowersLib's isVbusIn() tests 0x01 bit3, which the AXP2101 datasheet defines as
 * VINDPM status, not VBUS presence. Read PMU status1 (0x00) bit5 = VBUS_GD directly. */
static int pmu_raw_reg(uint8_t reg);
static int pmu_raw_reg(uint8_t reg)
{
    uint8_t v = 0;
    if (!s_dev || i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, 100) != ESP_OK) {
        return -1;
    }
    return v;
}

extern "C" bool wd_pmu_vbus_in(void)
{
    int st = pmu_raw_reg(0x00);
    return st >= 0 && (st & (1 << 5));
}
extern "C" bool wd_pmu_battery_present(void) { return PMU.isBatteryConnect(); }

extern "C" int wd_pmu_temp_c10(void)
{
    float t = PMU.getTemperature();
    if (t < -40.0f || t > 85.0f) {
        return -9999;
    }
    return (int)(t * 10.0f);
}

/* Raw die-temperature registers, for diagnosing the channel itself. */
extern "C" int wd_pmu_temp_raw(void)
{
    int h = pmu_raw_reg(0x3C);
    int l = pmu_raw_reg(0x3D);
    if (h < 0 || l < 0) {
        return -1;
    }
    return (h << 8) | l;
}

/* AXP2101 PWRKEY arrives as an IRQ, not a GPIO. IRQ_STATUS2 (0x49) bit 0 is a
 * short press; writing the bit back clears it. Enabled in IRQ_ENABLE2 (0x41).
 * Returns 1 on a short press, 0 otherwise, <0 on a bus error. */
extern "C" int wd_pmu_pwrkey_poll(void)
{
    int en = pmu_raw_reg(0x41);
    if (en >= 0 && !(en & 0x03)) {
        uint8_t v = (uint8_t)(en | 0x03);        /* short + long */
        pmu_write(WD_PMU_ADDR, 0x41, &v, 1);
    }
    int st = pmu_raw_reg(0x49);
    if (st < 0) {
        return -1;
    }
    if (st) {
        uint8_t clr = (uint8_t)st;
        pmu_write(WD_PMU_ADDR, 0x49, &clr, 1);
        ESP_LOGI(TAG, "irq2 status 0x%02x", st);
    }
    return (st & 0x01) ? 1 : 0;
}

extern "C" void wd_pmu_poweroff(void)
{
    PMU.shutdown();
}
