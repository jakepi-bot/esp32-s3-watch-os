/* The services the watch offers *as a peripheral*.
 *
 * ANCS needs none of this: the phone is the GATT server for ANCS and the watch is
 * the client. But a peripheral that advertises a service it does not want and
 * exposes an otherwise empty GATT database reads to iOS as an anonymous link, and
 * Settings > Bluetooth then shows only "Forget This Device" - no notification
 * sharing offered, whatever the advertisement says. A watch is expected to have a
 * name, a model, a firmware revision and a battery level; giving the phone those
 * is what makes it an accessory rather than a device.
 *
 * Appearance matters for the same reason: 0x0C41 tells iOS this is a wrist watch,
 * so it renders and classifies it as one.
 */

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "svc_gatt.h"
#include "watch_drivers.h"   /* wd_pmu_battery_pct */

static const char *TAG = "gatt";

/* GAP appearance, "Wrist-worn Watch" (Bluetooth SIG assigned number). */
#define WD_APPEARANCE_WATCH 0x0C41

static uint16_t s_batt_handle;
static uint8_t  s_batt_pct;

static const ble_uuid16_t k_dis_uuid   = BLE_UUID16_INIT(0x180A);
static const ble_uuid16_t k_bas_uuid   = BLE_UUID16_INIT(0x180F);
static const ble_uuid16_t k_mfr_uuid   = BLE_UUID16_INIT(0x2A29);
static const ble_uuid16_t k_model_uuid = BLE_UUID16_INIT(0x2A24);
static const ble_uuid16_t k_fw_uuid    = BLE_UUID16_INIT(0x2A26);
static const ble_uuid16_t k_hw_uuid    = BLE_UUID16_INIT(0x2A27);
static const ble_uuid16_t k_batt_uuid  = BLE_UUID16_INIT(0x2A19);

/* Static, writable copies: the GATT layer keeps the pointer, not the value. */
static char k_manufacturer[] = "watch-os";
static char k_model[]        = "AMOLED 2.06";
static char k_firmware[]     = "1.0.0";
static char k_hardware[]     = "ESP32-S3";

static int str_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt,
                      void *arg)
{
    (void)conn;
    (void)attr;
    const char *s = arg;
    int rc = os_mbuf_append(ctxt->om, s, strlen(s));
    return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int batt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt,
                       void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    uint8_t v = s_batt_pct;
    int rc = os_mbuf_append(ctxt->om, &v, 1);
    return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static const struct ble_gatt_svc_def k_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &k_dis_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {.uuid = &k_mfr_uuid.u, .access_cb = str_access, .arg = k_manufacturer,
             .flags = BLE_GATT_CHR_F_READ},
            {.uuid = &k_model_uuid.u, .access_cb = str_access, .arg = k_model,
             .flags = BLE_GATT_CHR_F_READ},
            {.uuid = &k_fw_uuid.u, .access_cb = str_access, .arg = k_firmware,
             .flags = BLE_GATT_CHR_F_READ},
            {.uuid = &k_hw_uuid.u, .access_cb = str_access, .arg = k_hardware,
             .flags = BLE_GATT_CHR_F_READ},
            {0}
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &k_bas_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {.uuid = &k_batt_uuid.u, .access_cb = batt_access,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY},
            {0}
        },
    },
    {0}
};

void wd_gatt_battery_update(void)
{
    int pct = wd_pmu_battery_pct();
    if (pct < 0) {
        return;
    }
    if (pct > 100) {
        pct = 100;
    }
    /* The service lookup only works once the host has synced, which is later than
     * registration: resolving it at init left the handle 0 and battery notifications
     * silently never fired. Reads worked, so it looked fine. Resolve before the
     * unchanged-value guard, or a steady charge level never gets there either. */
    if (!s_batt_handle) {
        ble_gatts_find_chr(&k_bas_uuid.u, &k_batt_uuid.u, NULL, &s_batt_handle);
    }
    if (pct == s_batt_pct) {
        return;
    }
    s_batt_pct = (uint8_t)pct;
    if (s_batt_handle) {
        /* Notify every subscriber; a phone with no subscription is a no-op. */
        ble_gatts_chr_updated(s_batt_handle);
    }
}

static void batt_timer_cb(void *arg)
{
    (void)arg;
    wd_gatt_battery_update();
}

/* What the phone will actually find: the two service handles and the battery
 * characteristic. Called from the console so registration can be asserted instead of
 * inferred from whether iOS happens to like the device. */
int wd_gatt_dump(char *out, size_t cap)
{
    uint16_t dis = 0, bas = 0;
    int d = ble_gatts_find_svc(&k_dis_uuid.u, &dis);
    int b = ble_gatts_find_svc(&k_bas_uuid.u, &bas);
    return snprintf(out, cap,
                    "dis=%d/%u bas=%d/%u batt_val=%u pct=%u appearance=0x%04x",
                    d, dis, b, bas, s_batt_handle, s_batt_pct, WD_APPEARANCE_WATCH);
}

void wd_gatt_init(void)
{
    int rc = ble_svc_gap_device_appearance_set(WD_APPEARANCE_WATCH);
    if (rc) {
        ESP_LOGW(TAG, "appearance: %d", rc);
    }

    ble_gatts_count_cfg(k_svcs);
    rc = ble_gatts_add_svcs(k_svcs);
    if (rc) {
        ESP_LOGE(TAG, "add services: %d", rc);
        return;
    }
    if (ble_gatts_find_chr(&k_bas_uuid.u, &k_batt_uuid.u, NULL, &s_batt_handle) == 0) {
        ESP_LOGI(TAG, "battery level handle %u", s_batt_handle);
    } else {
        ESP_LOGW(TAG, "no battery level handle");
    }

    int pct = wd_pmu_battery_pct();
    s_batt_pct = (uint8_t)(pct < 0 ? 100 : (pct > 100 ? 100 : pct));

    static esp_timer_handle_t t;
    if (!t) {
        esp_timer_create_args_t ta = {.callback = batt_timer_cb, .name = "gatt_batt"};
        esp_timer_create(&ta, &t);
        esp_timer_start_periodic(t, 60ULL * 1000 * 1000);
    }
    ESP_LOGI(TAG, "peripheral services up (appearance 0x%04x, battery %u%%)",
             WD_APPEARANCE_WATCH, s_batt_pct);
}
