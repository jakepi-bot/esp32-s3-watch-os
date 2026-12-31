#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_nimble_hci.h"
#include "host/ble_hs.h"
#include "host/ble_hs_adv.h"
#include "host/ble_store.h"
#include "esp_random.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
/* Defined in NimBLE's ble_store_config.c but not declared in this fork's public
 * header. ESP-IDF's own bleprph calls it to install the NVS-backed bond store. */
void ble_store_config_init(void);
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "ancs_parse.h"
#include "settings.h"
#include "ui.h"
#include "svc_ancs.h"
#include "svc_gatt.h"
#include "svc_notif.h"
#include "svc_conn.h"

static const char *TAG = "ancs";

/* 7905F431-B5CE-4E99-A40F-4B1E122D00D0 and friends, little-endian on the wire. */
static const ble_uuid128_t k_svc = BLE_UUID128_INIT(
    0xd0, 0x00, 0x2d, 0x12, 0x1e, 0x4b, 0x0f, 0xa4, 0x99, 0x4e, 0xce, 0xb5, 0x31, 0xf4, 0x05, 0x79);
static const ble_uuid128_t k_ns = BLE_UUID128_INIT(
    0xbd, 0x1d, 0xa2, 0x99, 0xe6, 0x25, 0x58, 0x8c, 0xd9, 0x42, 0x01, 0x63, 0x0d, 0x12, 0xbf, 0x9f);
static const ble_uuid128_t k_ds = BLE_UUID128_INIT(
    0xfb, 0x7b, 0x7c, 0xce, 0x6a, 0xb3, 0x44, 0xbe, 0xb5, 0x4b, 0xd6, 0x24, 0xe9, 0xc6, 0xea, 0x22);
static const ble_uuid128_t k_cp = BLE_UUID128_INIT(
    0xd9, 0xd9, 0xaa, 0xfd, 0xbd, 0x9b, 0x21, 0x98, 0xa8, 0x49, 0xe1, 0x45, 0xf3, 0xd8, 0xd1, 0x69);

typedef enum {
    ST_IDLE = 0, ST_ADVERTISING, ST_CONNECTED, ST_SECURING, ST_DISCOVERING,
    ST_SUBSCRIBING, ST_READY,
} ancs_state_t;

static const char *k_state_names[] = {
    "idle", "advertising", "connected", "pairing", "discovering", "subscribing", "ready",
};

static esp_timer_handle_t s_cccd_timer;
static uint16_t s_pk_conn = BLE_HS_CONN_HANDLE_NONE;   /* connection mid-pairing */

static struct {
    ancs_state_t state;
    uint16_t conn;
    uint16_t mtu;
    uint16_t ns_val, ns_cccd;
    uint16_t ds_val, ds_cccd;
    uint16_t cp_val;
    uint32_t pending_uid;
    bool have_pending;
    int64_t pending_at;      /* when the attribute request went out */
    uint32_t queued[16];     /* notification uids waiting their turn */
    uint8_t q_head, q_tail;
    ancs_reasm_t reasm;
    int received;
    bool encrypted;   /* link is up and encrypted right now */
    int  svc_count;   /* services seen in the last full enumeration */
    int  ancs_found;
    uint16_t ancs_start, ancs_end;
} s;

static bool s_running;
static esp_timer_handle_t s_watchdog;
static esp_timer_handle_t s_sec_timer;
static esp_timer_handle_t s_resub_timer;
static int  s_resub_left;      /* attempts left in the current link */
static bool s_notif_seen;      /* any notification arrived on this link */
static esp_timer_handle_t s_adv_timer;
static bool s_adv_paused;
static int64_t s_pause_ms;     /* when the radio was handed to Wi-Fi */
static uint8_t s_own_addr_type;
static char s_name[16] = "Watch";
static bool s_bonded;      /* peer keys are stored: a phone may reconnect any time */
static uint8_t s_adv_bytes[31], s_rsp_bytes[31];
static int s_adv_len, s_rsp_len;

/* ---- event log ---------------------------------------------------------- */
/* A pairing failure is rare, needs the phone in hand and is over in seconds; the
 * only way to look at it afterwards is to keep the last handful of events. */
#define EVLOG_N    48
#define EVLOG_LEN  96
static char s_evlog[EVLOG_N][EVLOG_LEN];
static int  s_ev_head;
static int  s_ev_count;

static void evlog(const char *fmt, ...)
{
    char line[EVLOG_LEN];
    int64_t ms = esp_timer_get_time() / 1000;
    int n = snprintf(line, sizeof(line), "%5lld.%03lld ", (long long)(ms / 1000),
                     (long long)(ms % 1000));
    va_list ap;
    va_start(ap, fmt);
    if (n > 0 && n < (int)sizeof(line)) {
        vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    }
    va_end(ap);
    snprintf(s_evlog[s_ev_head], EVLOG_LEN, "%s", line);
    s_ev_head = (s_ev_head + 1) % EVLOG_N;
    if (s_ev_count < EVLOG_N) {
        s_ev_count++;
    }
}

int wd_ancs_evlog_dump(char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    size_t used = 0;
    int start = (s_ev_head - s_ev_count + EVLOG_N) % EVLOG_N;
    for (int i = 0; i < s_ev_count; i++) {
        int n = snprintf(out + used, cap - used, "%s\n", s_evlog[(start + i) % EVLOG_N]);
        if (n < 0) {
            break;
        }
        used += (size_t)n;
        if (used + 1 >= cap) {
            used = cap - 1;
            break;
        }
    }
    out[used] = 0;
    return (int)used;
}

bool wd_ancs_bonded(void) { return s_bonded; }

/* Hex of the advertising packet and the scan response, for the console and the
 * suite: "1107" = complete 128-bit UUID list holding one UUID, "1115" = solicited. */
void wd_ancs_adv_hex(char *adv, size_t adv_cap, char *rsp, size_t rsp_cap)
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < s_adv_len && (size_t)(i * 2 + 2) < adv_cap; i++) {
        adv[i * 2] = hx[s_adv_bytes[i] >> 4];
        adv[i * 2 + 1] = hx[s_adv_bytes[i] & 15];
        adv[i * 2 + 2] = 0;
    }
    for (int i = 0; i < s_rsp_len && (size_t)(i * 2 + 2) < rsp_cap; i++) {
        rsp[i * 2] = hx[s_rsp_bytes[i] >> 4];
        rsp[i * 2 + 1] = hx[s_rsp_bytes[i] & 15];
        rsp[i * 2 + 2] = 0;
    }
}
bool wd_ancs_adv_active(void) { return ble_gap_adv_active(); }
const char *wd_ancs_local_name(void) { return s_name; }

static void advertise(void);
static void start_discovery(void);
static void subscribe_all(void);

/* A central that never finishes pairing (or a phone that is not an iPhone) must not
 * hold the only connection slot: fall through to discovery, and hang up if the peer
 * turns out not to speak ANCS, so the real phone can get in. */
static void release_peer(const char *why)
{
    if (s.conn) {
        ESP_LOGW(TAG, "%s, disconnecting", why);
        ble_gap_terminate(s.conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void watchdog_cb(void *arg)
{
    (void)arg;
    if (s.state == ST_SECURING) {
        /* Still unencrypted. Enumerate anyway: reading the service list needs no
         * encryption, and it is the only way to tell a peer that withholds ANCS from
         * a peer where our lookup is wrong. */
        evlog("no encryption, enumerating anyway");
        start_discovery();
    } else if (s.state == ST_SUBSCRIBING && !s.ns_cccd && !s.ds_cccd) {
        if (s.ancs_found) {
            /* The phone does have ANCS: the lookup failed, so look again rather than
             * hanging up. Dropping the link here is what made pairing loop. */
            evlog("ANCS found but no cccd, rediscovering");
            start_discovery();
            return;
        }
        evlog("peer never subscribed to ANCS, dropping it");
        release_peer("peer has no ANCS");
    }
}

/* iOS finishes its own connection procedure before it is ready for a security
 * request. Initiating SMP inside the connect callback raced that and the link came
 * down; a short delay lets the phone get there first, and the ENC_CHANGE handler
 * covers the phone initiating on its own. */
/* Long enough that a central which is going to initiate (the iPhone's Bluetooth
 * settings, a Linux central's pair) gets there first - pushing a request into that
 * window makes the peer cancel. Short enough that a phone which never initiates on
 * its own still gets asked well inside the ~20 s it will hold an idle link. At
 * twenty seconds the phone had already hung up, and the request was never sent at
 * all: the 8 s discovery watchdog flipped the state and the guard skipped it. */
#define SEC_DELAY_MS 6000

static void sec_timer_cb(void *arg)
{
    (void)arg;
    if (!s.conn || s.encrypted) {
        /* Already encrypted: the peer started pairing and won the race, which is the
         * outcome we want. Asking again here is what makes a central cancel. */
        return;
    }
    /* DISCOVERING is included on purpose: the watchdog flips the state at 8 s, and
     * the guard used to treat that as "already handled", so a phone that had not yet
     * asked for encryption was never asked either. That is why a phone could connect,
     * sit there unencrypted and drop without a single SMP packet on the air. */
    if (s.state != ST_CONNECTED && s.state != ST_SECURING && s.state != ST_DISCOVERING) {
        return;
    }
    int rc = ble_gap_security_initiate(s.conn);
    evlog("security initiate rc=%d", rc);
    /* EALREADY / EBUSY mean the peer is already running its own pairing: that is the
     * good case, and pushing a second procedure is what broke the link. */
    if (rc != 0 && rc != 2 && rc != 13) {
        ESP_LOGW(TAG, "security_initiate: %d, discovering anyway", rc);
        start_discovery();
    }
}

const char *wd_ancs_state_name(void)
{
    return k_state_names[s.state <= ST_READY ? s.state : ST_IDLE];
}

bool wd_ancs_running(void) { return s_running; }
bool wd_ancs_connected(void) { return s.state >= ST_CONNECTED; }
bool wd_ancs_encrypted(void) { return s.state >= ST_DISCOVERING; }
int wd_ancs_received(void) { return s.received; }

/* ---------------- control point ---------------- */

static int on_cp_write(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr,
                       void *arg)
{
    (void)conn; (void)attr; (void)arg;
    if (err && err->status != 0) {
        /* Was a log-only warning, so a rejected CCCD write left the watch sitting
         * there "subscribed" and silent. */
        evlog("write failed status=%d hdl=%u", err->status, attr ? attr->handle : 0);
        ESP_LOGW(TAG, "control point write failed: %d", err->status);
    }
    return 0;
}

/* A subscription is only real if the phone holds it: read the CCCD back rather
 * than assuming the write landed. Silent "subscribed, no data" looks identical. */
static int on_cccd_read(uint16_t conn, const struct ble_gatt_error *err,
                        struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    const char *which = (const char *)arg;
    uint8_t v[4] = {0};
    uint16_t n = 0;
    int status = err ? err->status : -1;

    if (status != 0) {
        evlog("cccd %s read failed %d", which, status);
        return 0;
    }
    if (attr && attr->om) {
        n = OS_MBUF_PKTLEN(attr->om);
        if (n > sizeof(v)) {
            n = sizeof(v);
        }
        ble_hs_mbuf_to_flat(attr->om, v, sizeof(v), &n);
    }
    evlog("cccd %s=%02x len=%u", which, v[0], (unsigned)n);
    return 0;
}

static void cccd_check_cb(void *arg)
{
    (void)arg;
    if (!s.conn) {
        return;
    }
    if (s.ns_cccd) {
        ble_gattc_read(s.conn, s.ns_cccd, on_cccd_read, "ns");
    }
    if (s.ds_cccd) {
        ble_gattc_read(s.conn, s.ds_cccd, on_cccd_read, "ds");
    }
}

static void request_attributes(uint32_t uid)
{
    if (!s.cp_val) {
        return;
    }
    uint8_t cmd[16];
    const uint8_t attrs[] = {ANCS_ATTR_APP_ID, ANCS_ATTR_TITLE, ANCS_ATTR_MESSAGE};
    const uint16_t maxlen[] = {24, 60, 96};
    size_t n = ancs_build_get_attrs(cmd, sizeof(cmd), uid, attrs, maxlen, 3);
    if (!n) {
        return;
    }
    ancs_reasm_begin(&s.reasm);
    s.pending_uid = uid;
    s.have_pending = true;
    int rc = ble_gattc_write_flat(s.conn, s.cp_val, cmd, n, on_cp_write, NULL);
    s.pending_at = esp_timer_get_time();
    evlog("cp write rc=%d n=%u uid=%u", rc, (unsigned)n, (unsigned)uid);
    if (rc) {
        /* A refused Control Point write leaves have_pending set and the queue stalled. */
        s.have_pending = false;
    }
    ESP_LOGI(TAG, "asked for attributes of uid %u", (unsigned)uid);
}

/* iOS delivers the whole backlog in one burst, a dozen events within a few
 * milliseconds. Fetching each one the moment it arrives reset the reassembly buffer
 * under the response that was still inbound, so not a single notification completed.
 * They queue here and are fetched strictly one at a time. */
static void ancs_pump(void)
{
    if (s.have_pending || s.q_head == s.q_tail) {
        return;
    }
    uint32_t uid = s.queued[s.q_head % 16];
    s.q_head++;
    request_attributes(uid);
}

static void ancs_enqueue(uint32_t uid)
{
    for (uint8_t i = s.q_head; i != s.q_tail; i++) {
        if (s.queued[i % 16] == uid) {
            return;
        }
    }
    if ((uint8_t)(s.q_tail - s.q_head) >= 16) {
        return;   /* full: a lost notification beats stalling the link */
    }
    s.queued[s.q_tail % 16] = uid;
    s.q_tail++;
}

/* ---------------- gatt events ---------------- */

static int on_subscribe(uint16_t attr_handle, const uint8_t *data, uint16_t len)
{
    (void)attr_handle;
    /* No have_pending gate here: it is only ever set by the attribute request this
     * function issues, so requiring it rejected every notification on the first line
     * and nothing downstream could ever run. */
    if (len < 8) {
        return 0;
    }
    if (data[0] != ANCS_EVENT_ADDED) {
        if (data[0] == ANCS_EVENT_REMOVED) {
            ancs_event_t e;
            if (ancs_parse_event(data, len, &e)) {
                /* drop it from the list: the phone says it is gone */
                int n = wd_notif_count();
                for (int i = 0; i < n; i++) {
                    const wd_notif_t *it = wd_notif_get(i);
                    if (it && it->uid == e.uid) {
                        wd_notif_remove(i);
                        break;
                    }
                }
            }
        }
        return 0;
    }
    ancs_event_t e;
    if (!ancs_parse_event(data, len, &e)) {
        return 0;
    }
    if (wd_notif_seen(e.uid)) {
        return 0;
    }
    ancs_enqueue(e.uid);
    ancs_pump();
    return 0;
}

static int on_data_source(uint16_t attr_handle, const uint8_t *data, uint16_t len)
{
    (void)attr_handle;
    if (!s.have_pending) {
        return 0;
    }
    if (!s.reasm.have_uid && s.reasm.hdr_have == 0) {
        char hx[40] = {0};
        int nh = len < 12 ? (int)len : 12;
        for (int i = 0; i < nh; i++) {
            snprintf(hx + i * 3, 4, "%02x ", data[i]);
        }
        evlog("ds head %s", hx);
    }
    /* iOS prefixes the attribute reply with a command byte before the uid, so the
     * first attribute header sits at offset 5, not 4. Parsing from 4 read a length of
     * 4864 and waited for bytes that never arrived, which is why nothing ever
     * completed. Detect the prefix by checking where the uid we asked for appears. */
    if (!s.reasm.have_uid && s.reasm.hdr_have == 0 && len >= 5) {
        uint32_t echoed = (uint32_t)data[1] | ((uint32_t)data[2] << 8) |
                          ((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 24);
        if (echoed == s.pending_uid) {
            data++;
            len--;
        }
    }
    ancs_reasm_feed(&s.reasm, data, len);
    if (!ancs_reasm_complete(&s.reasm)) {
        return 0;
    }
    const char *app = ancs_reasm_attr(&s.reasm, ANCS_ATTR_APP_ID);
    const char *title = ancs_reasm_attr(&s.reasm, ANCS_ATTR_TITLE);
    const char *msg = ancs_reasm_attr(&s.reasm, ANCS_ATTR_MESSAGE);

    char appname[24] = {0};
    if (app) {
        /* bundle ids are long and latinate: keep the last path component */
        const char *dot = strrchr(app, '.');
        snprintf(appname, sizeof(appname), "%s", dot && dot[1] ? dot + 1 : app);
    }
    bool ok = wd_notif_add(s.pending_uid, NC_OTHER, appname[0] ? appname : "iPhone",
                           title ? title : "", msg ? msg : "");
    evlog("ds done attrs=%d ok=%d app=%s", s.reasm.done_count, (int)ok,
          appname[0] ? appname : "-");
    if (ok) {
        s.received++;
    }
    s.have_pending = false;
    ancs_pump();
    return 0;
}

/* Advertising keeper: a disconnect, a failed start or a paused radio can leave the
 * watch silent, and a watch that is not advertising is a watch the phone cannot
 * reconnect to. Restarting it from inside the disconnect callback failed with
 * EALREADY and, retried in a tight loop, exhausted NimBLE's buffers, so this runs
 * on a timer and backs off instead of hammering the controller. */
static int s_adv_fails;
static int64_t s_adv_next_try_ms;

/* Fast advertising forever is what NimBLE does by default and it costs radio time
 * all day. Once nothing has been connected for two minutes, back off to 500 ms:
 * iOS still finds the watch within a scan cycle, and the air is quieter for Wi-Fi.
 * A connect drops it straight back to fast. */
static bool s_slow_adv;
static int64_t s_last_link_ms;

int wd_ancs_adv_interval_ms(void)
{
    return s_slow_adv ? 1000 : 60;
}

/* Two link profiles. Fast is for a lit screen: an alert lands in tens of milliseconds.
 * Slow is for a dark one - 200-300 ms intervals with a latency of four let the radio
 * skip up to four anchors, so it listens about once a second instead of thirty times,
 * and the supervision timeout is the longest iOS allows (5 s) so the link survives a
 * few lost anchors without dropping. Notifications can be up to ~1.2 s late, which is
 * invisible on a watch that is not being looked at. */
static bool s_link_slow;

void wd_ancs_set_power_saver(bool on)
{
    if (!s.conn || s_link_slow == on) {
        return;
    }
    struct ble_gap_upd_params up = {0};
    if (on) {
        up.itvl_min = 160;              /* 200 ms */
        up.itvl_max = 240;              /* 300 ms */
        up.latency = 4;                 /* (1+4) x 300 ms = 1.5 s < 5 s timeout */
        up.supervision_timeout = 500;   /* 5 s; iOS refuses anything above 6 s */
    } else {
        up.itvl_min = 24;               /* 30 ms */
        up.itvl_max = 40;               /* 50 ms */
        up.latency = 0;
        up.supervision_timeout = 800;   /* 8 s, as before */
    }
    int rc = ble_gap_update_params(s.conn, &up);
    evlog("link %s rc=%d", on ? "slow" : "fast", rc);
    if (rc == 0) {
        s_link_slow = on;
    }
}

void wd_ancs_link_params(int *itvl_ms, int *latency, int *timeout_ms)
{
    *itvl_ms = *latency = *timeout_ms = -1;
    if (!s.conn) {
        return;
    }
    struct ble_gap_conn_desc d;
    if (ble_gap_conn_find(s.conn, &d) != 0) {
        return;
    }
    *itvl_ms = (int)d.conn_itvl * 125 / 100;
    *latency = d.conn_latency;
    *timeout_ms = (int)d.supervision_timeout * 10;
}
static const int64_t s_boot_ms = 0;   /* esp_timer starts at zero: uptime in ms */

static void adv_keeper_cb(void *arg)
{
    (void)arg;
    if (!s_running) {
        return;
    }
    /* A scan takes seconds. A pause that has lasted longer than the longest scan is
     * a pause nobody is going to lift - and while it is up the keeper skips, so the
     * watch stays silent until it reboots. That is exactly "Bluetooth will not
     * reconnect", so expire it here. */
    if (s_adv_paused) {
        int64_t held = esp_timer_get_time() / 1000 - s_pause_ms;
        if (held > 30000) {
            evlog("radio pause held %lld s, resuming", (long long)(held / 1000));
            ESP_LOGW(TAG, "advertising pause stuck %lld s, resuming", (long long)(held / 1000));
            s_adv_paused = false;
        } else {
            return;
        }
    }
    if (s.state >= ST_CONNECTED) {
        /* A link that the controller no longer has, but no disconnect event ever
         * reported, holds the only connection slot forever: the phone is refused and
         * the keeper sees "connected" and stays quiet. Ask the stack whether the
         * handle is still real. */
        struct ble_gap_conn_desc d;
        if (s.conn && ble_gap_conn_find(s.conn, &d) != 0) {
            evlog("link %d vanished, resetting state", s.conn);
            ESP_LOGW(TAG, "link %d vanished without a disconnect, resetting", s.conn);
            s.state = ST_IDLE;
            s.encrypted = false;
            s.conn = 0;
            s.have_pending = false;
            s.ns_cccd = s.ds_cccd = s.ns_val = s.ds_val = s.cp_val = 0;
        }
        return;
    }
    /* A watch that has never connected since boot is the common case (phone out of
     * range, or not paired yet) and it used to stay at 100 ms advertising forever,
     * because the backoff was anchored on the last connection time. Anchor it on
     * boot when there has been no connection yet. */
    int64_t ref_ms = s_last_link_ms ? s_last_link_ms : s_boot_ms;
    int64_t idle_ms = esp_timer_get_time() / 1000 - ref_ms;
    if (!s_slow_adv && idle_ms > 30000) {
        s_slow_adv = true;
        evlog("no link for %lld s, slow advertising", (long long)(idle_ms / 1000));
        if (ble_gap_adv_active()) {
            ble_gap_adv_stop();      /* restart below with the new interval */
        }
    }
    if (ble_gap_adv_active()) {
        s_adv_fails = 0;
        s_adv_next_try_ms = 0;
        return;
    }
    int64_t now = esp_timer_get_time() / 1000;
    if (now < s_adv_next_try_ms) {
        return;
    }
    evlog("advertising was down (fail %d), restarting", s_adv_fails);
    advertise();
    if (!ble_gap_adv_active()) {
        s_adv_fails++;
        /* the controller needs a moment after a disconnect; hammering it makes it
         * worse and leaks the advertising buffers */
        s_adv_next_try_ms = now + (s_adv_fails > 3 ? 5000 : 1000);
    } else {
        s_adv_fails = 0;
        s_adv_next_try_ms = 0;
    }
}

static int gap_event(struct ble_gap_event *event, void *arg);

/* ---------------- discovery ---------------- */

/* iOS creates the ANCS subscription in the seconds between pairing and the user
 * answering "Allow ... to receive your iPhone notifications?", and a subscription
 * made before that answer is dead: the CCCD write succeeds and nothing is ever
 * delivered. Re-writing it afterwards is what produces the backlog iOS sends on a
 * live subscription - every notification already on the phone, flagged pre-existing.
 * So: if nothing has arrived on an encrypted link, write the CCCDs again a few
 * times. Idempotent, and harmless when the phone simply has nothing to say. */
/* iOS only streams to an accessory the user has granted notification sharing to,
 * and that grant is given when the accessory registers - it can come long after
 * pairing, so a subscription written before it stays silent and has to be made
 * again. Three tries over 30 s gave up roughly when the phone was still deciding;
 * keep offering for five minutes, which costs two writes every 15 s. */
#define RESUB_MS 15000
#define RESUB_TRIES 20

static void resub_cb(void *arg)
{
    (void)arg;
    if (!s.conn || !s.encrypted || s_notif_seen || s_resub_left <= 0) {
        return;
    }
    if (s.have_pending && (esp_timer_get_time() - s.pending_at) > 4000000) {
        evlog("attr request timed out, moving on");
        s.have_pending = false;
        ancs_pump();
    }
    s_resub_left--;
    if (s_resub_left % 4 == 0) {
        /* iOS is allowed to publish ANCS only after the grant, so look again
         * rather than writing to a service it may have changed underneath us. */
        evlog("no notifications yet, rediscovering (left=%d)", s_resub_left);
        start_discovery();
    } else {
        evlog("no notifications yet, resubscribing (left=%d)", s_resub_left);
        subscribe_all();
    }
}

/* One GATT client procedure per connection at a time: two writes issued back to back
 * mean the second returns EBUSY and, with the return value ignored, half the
 * subscription silently disappears. So each write is issued from the previous one's
 * completion - and a rejected write no longer stops the other, which is how a single
 * bad handle left nothing registered at all. */
static uint8_t s_cccd_tried_ds, s_cccd_tried_ns;

static void write_cccd(uint16_t handle);

static int on_cccd_written(uint16_t conn, const struct ble_gatt_error *err,
                           struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    (void)attr;
    uint16_t h = (uint16_t)(uintptr_t)arg;

    if (!err || err->status != 0) {
        evlog("cccd write %u failed %d", h, err ? err->status : -1);
    } else {
        evlog("cccd write %u ok", h);
    }

    if (!s_cccd_tried_ds && s.ds_cccd) {
        s_cccd_tried_ds = 1;
        write_cccd(s.ds_cccd);
        return 0;
    }
    if (!s_cccd_tried_ns && s.ns_cccd) {
        s_cccd_tried_ns = 1;
        write_cccd(s.ns_cccd);
        return 0;
    }

    /* Both offered: read them back rather than assume. */
    if (s_cccd_timer) {
        esp_timer_stop(s_cccd_timer);
        esp_timer_start_once(s_cccd_timer, 2ULL * 1000 * 1000);
    }
    return 0;
}

static void write_cccd(uint16_t handle)
{
    /* Two bytes, not one. The CCCD is a 16-bit value and iOS rejects a 1-byte write
     * with INVALID_ATTR_VALUE_LEN (0x0D), so every subscription attempt failed while
     * reading the descriptor back showed a perfectly ordinary "00" and no error path
     * was hit. A single byte is legal per spec, which is why this is easy to miss. */
    uint8_t on[2] = {0x01, 0x00};
    int rc = ble_gattc_write_flat(s.conn, handle, on, sizeof(on), on_cccd_written,
                                  (void *)(uintptr_t)handle);
    if (rc) {
        evlog("cccd write %u refused %d", handle, rc);
    }
}

static void subscribe_all(void)
{
    /* Data Source first: iOS starts streaming as soon as Notification Source is on. */
    s_cccd_tried_ds = s_cccd_tried_ns = 0;
    if (s.ns_cccd) {
        s_cccd_tried_ns = 1;
        write_cccd(s.ns_cccd);
    } else if (s.ds_cccd) {
        s_cccd_tried_ds = 1;
        write_cccd(s.ds_cccd);
    }
    s.state = ST_READY;
    if (s_resub_timer) {
        esp_timer_stop(s_resub_timer);
        esp_timer_start_once(s_resub_timer, (uint64_t)RESUB_MS * 1000);
    }
    ESP_LOGI(TAG, "subscribed (ds=%u ns=%u cp=%u) attempts_left=%d",
             s.ds_cccd, s.ns_cccd, s.cp_val, s_resub_left);
}

/* The CCCD is whatever descriptor the phone puts after a characteristic, and it is
 * not always value+1: iOS answers a 1-byte write to value+1 with INVALID_ATTR_VALUE_LEN
 * (0x0D), which is how the Data Source handle ended up pointing at the wrong
 * attribute and nothing ever registered. Discover the 0x2902 descriptors. */
static int on_dsc_disc(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val,
                       const struct ble_gatt_dsc *dsc, void *arg)
{
    (void)conn;
    (void)arg;
    static const ble_uuid16_t k_cccd = BLE_UUID16_INIT(0x2902);

    if (err->status == BLE_HS_EDONE) {
        if (s.ns_cccd && s.ds_cccd) {
            evlog("cccd handles ns=%u ds=%u", s.ns_cccd, s.ds_cccd);
            subscribe_all();
        } else {
            evlog("ANCS cccd missing ns=%u ds=%u vals ns=%u cp=%u ds=%u span=%u-%u",
                  s.ns_cccd, s.ds_cccd, s.ns_val, s.cp_val, s.ds_val, s.ancs_start, s.ancs_end);
        }
        return 0;
    }
    if (err->status != 0 || !dsc) {
        if (err && err->status != 0) {
            evlog("dsc disc status %d at chr %u", err->status, chr_val);
        }
        return 0;
    }
    if (dsc->uuid.u.type == BLE_UUID_TYPE_16) {
        evlog("dsc %u uuid=0x%04x chr=%u", dsc->handle, dsc->uuid.u16.value, chr_val);
    } else {
        evlog("dsc %u uuid128 chr=%u", dsc->handle, chr_val);
    }
    if (ble_uuid_cmp(&dsc->uuid.u, &k_cccd.u) != 0) {
        return 0;
    }
    (void)chr_val;
    /* NimBLE reports the discovery's start handle as chr_val for every descriptor in
     * the range, so that field cannot tell these apart. Ownership is positional: a
     * descriptor belongs to the characteristic whose value handle precedes it (iOS
     * puts ANCS in the order CP, DS, NS, so handle order is not the expected one). */
    {
        uint16_t h = dsc->handle;
        uint16_t best = 0;
        int owner = 0;

        if (s.ns_val && s.ns_val < h && s.ns_val > best) {
            best = s.ns_val;
            owner = 1;
        }
        if (s.ds_val && s.ds_val < h && s.ds_val > best) {
            best = s.ds_val;
            owner = 2;
        }
        if (s.cp_val && s.cp_val < h && s.cp_val > best) {
            best = s.cp_val;
            owner = 3;
        }
        if (owner == 1) {
            s.ns_cccd = h;
        } else if (owner == 2) {
            s.ds_cccd = h;
        }
    }
    return 0;
}

static int on_chr_disc(uint16_t conn, const struct ble_gatt_error *err,
                       const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    if (err->status == BLE_HS_EDONE) {
        if (s.ns_val && s.ds_val && s.cp_val) {
            s.ns_cccd = 0;
            s.ds_cccd = 0;
            ble_gattc_disc_all_dscs(conn, s.ns_val, s.ancs_end, on_dsc_disc, NULL);
        } else {
            evlog("ANCS chars missing ns=%u ds=%u cp=%u", s.ns_cccd, s.ds_cccd, s.cp_val);
            ESP_LOGW(TAG, "ANCS characteristics missing (ns=%u ds=%u cp=%u)",
                     s.ns_cccd, s.ds_cccd, s.cp_val);
            s.state = ST_CONNECTED;
            if (s_watchdog) {
                esp_timer_stop(s_watchdog);
                esp_timer_start_once(s_watchdog, 2ULL * 1000 * 1000);
            }
        }
        return 0;
    }
    if (err->status != 0 || !chr) {
        return 0;
    }
    /* Say which handle carries which characteristic: if notifications arrive on a
     * handle we have not labelled Notification Source they are dropped in silence. */
    if (ble_uuid_cmp(&chr->uuid.u, &k_ns.u) == 0) {
        s.ns_val = chr->val_handle;
        evlog("ancs NS at %u", chr->val_handle);
    } else if (ble_uuid_cmp(&chr->uuid.u, &k_ds.u) == 0) {
        s.ds_val = chr->val_handle;
        evlog("ancs DS at %u", chr->val_handle);
    } else if (ble_uuid_cmp(&chr->uuid.u, &k_cp.u) == 0) {
        s.cp_val = chr->val_handle;
        evlog("ancs CP at %u", chr->val_handle);
    }
    (void)conn;
    return 0;
}

/* Enumerate every service rather than asking for ANCS by UUID. A by-UUID lookup for a
 * service the peer has not published comes back empty with no error, so "not there" and
 * "not asking correctly" look identical. Listing the services says which it is. */
static int on_all_svc(uint16_t conn, const struct ble_gatt_error *err,
                      const struct ble_gatt_svc *svc, void *arg)
{
    (void)arg;
    if (err->status == BLE_HS_EDONE) {
        evlog("svc scan: %d services, ancs=%d", s.svc_count, s.ancs_found);
        if (s.ancs_found) {
            s.state = ST_SUBSCRIBING;
            ble_gattc_disc_all_chrs(conn, s.ancs_start, s.ancs_end, on_chr_disc, NULL);
        } else {
            s.state = ST_CONNECTED;
        }
        return 0;
    }
    if (err->status != 0 || !svc) {
        evlog("svc scan error %d after %d", err->status, s.svc_count);
        return 0;
    }
    s.svc_count++;
    if (s.svc_count <= 8) {
        char buf[40];
        ble_uuid_to_str(&svc->uuid.u, buf);
        evlog("svc%d %s", s.svc_count, buf);
    }
    if (ble_uuid_cmp(&svc->uuid.u, &k_svc.u) == 0) {
        s.ancs_found = 1;
        s.ancs_start = svc->start_handle;
        s.ancs_end = svc->end_handle;
    }
    return 0;
}

static void start_discovery(void)
{
    s.state = ST_DISCOVERING;
    s.svc_count = 0;
    s.ancs_found = 0;
    memset(&s.ns_val, 0, 10);
    ble_gattc_disc_all_svcs(s.conn, on_all_svc, NULL);
}

/* ---------------- connection ---------------- */

static bool s_adv_data_set;

static int adv_start_only(void)
{
    struct ble_gap_adv_params ap = {0};
    ap.conn_mode = BLE_GAP_CONN_MODE_UND;
    ap.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* NimBLE's default is fast advertising forever, and on a board with no 32 kHz
     * crystal every advertising event is a full radio wake on the main XTAL. One
     * second is still found by a phone in seconds; 60 ms is kept for the half minute
     * after boot or a disconnect, when the phone is expected to be reaching for us. */
    ap.itvl_min = BLE_GAP_ADV_ITVL_MS(s_slow_adv ? 1000 : 60);
    ap.itvl_max = BLE_GAP_ADV_ITVL_MS(s_slow_adv ? 1100 : 90);
    return ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &ap, gap_event, NULL);
}

/* The advertising data is set once and then left alone. Re-serialising it on every
 * restart allocated a buffer each time and eventually failed with ENOMEM (0x207),
 * after which the watch could not advertise at all - a silent watch that no phone
 * can reach. */
static void advertise(void)
{
    struct ble_hs_adv_fields fields = {0};
    struct ble_hs_adv_fields rsp = {0};

    if (!s_adv_data_set) {
        /* The ANCS UUID has to be in the advertising packet itself: iOS decides
         * whether an accessory may receive notifications by looking there, and with
         * the UUID only in the scan response the phone connects and then drops the
         * link without ever offering the notification prompt. A 128-bit UUID (18
         * bytes) plus a name will not both fit in 31, so the name moves to the scan
         * response - which is where Apple's own accessories put it. */
        fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
        fields.tx_pwr_lvl_is_present = 1;
        fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

        uint8_t addr[6] = {0};
        if (ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr, NULL) == 0) {
            snprintf(s_name, sizeof(s_name), "Watch-%02X%02X", addr[4], addr[5]);
        } else {
            snprintf(s_name, sizeof(s_name), "Watch-%04X", (unsigned)(esp_random() & 0xFFFF));
        }
        ble_svc_gap_device_name_set(s_name);
        /* Solicited (0x15), not a service list (0x07). The phone is the GATT
         * SERVER here - it owns the ANCS service and we are the client - so the
         * advert is a request for a service the peer provides, which is exactly
         * what a solicitation means. Advertising it as one of our own services
         * describes a service we do not have. */
        fields.sol_uuids128 = (ble_uuid128_t *)&k_svc;
        fields.sol_num_uuids128 = 1;

        /* Serialize the same structs the controller will carry, so the
         * advertisement can be asserted byte-for-byte from this side instead of
         * trusting field names. 0x15 is the solicited 128-bit list; a 0x07 here
         * would claim the ANCS service lives on this device, which it does not. */
        uint8_t n = 0;
        if (ble_hs_adv_set_fields(&fields, s_adv_bytes, &n, sizeof(s_adv_bytes)) == 0) {
            s_adv_len = n;
        }
        n = 0;

        int rc = ble_gap_adv_set_fields(&fields);
        if (rc) {
            evlog("adv fields failed rc=%d", rc);
            ESP_LOGE(TAG, "adv fields: %d", rc);
            return;
        }

        /* ANCS as a *service* UUID, complete list. A peripheral has nothing to
         * solicit; LightBlue showing it under kCBAdvDataSolicitedServiceUUIDs was
         * the tell that this used to be the wrong field. */
        rsp.name = (uint8_t *)s_name;
        rsp.name_len = strlen(s_name);
        rsp.name_is_complete = 1;
        if (ble_hs_adv_set_fields(&rsp, s_rsp_bytes, &n, sizeof(s_rsp_bytes)) == 0) {
            s_rsp_len = n;
        }
        rc = ble_gap_adv_rsp_set_fields(&rsp);
        if (rc) {
            ESP_LOGW(TAG, "adv rsp fields: %d", rc);
        }
        s_adv_data_set = true;
    }

    int rc = adv_start_only();
    if (rc && rc != BLE_HS_EALREADY) {
        evlog("adv start FAILED rc=%d", rc);
        ESP_LOGE(TAG, "adv start: %d", rc);
        return;
    }
    if (!ble_gap_adv_active()) {
        evlog("adv start rc=%d but not active", rc);
    }
    s.state = ble_gap_adv_active() ? ST_ADVERTISING : ST_IDLE;
    evlog("advertising as %s (active=%d)", s_name, ble_gap_adv_active());
    ESP_LOGI(TAG, "advertising as %s (active=%d)", s_name, ble_gap_adv_active());
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s.conn = event->connect.conn_handle;
            s.state = ST_SECURING;
            s_slow_adv = false;              /* answer the phone fast while it is here */
            s_last_link_ms = esp_timer_get_time() / 1000;
            wd_conn_coex_yield_to_bt();   /* a live BLE link must not be starved */
            /* A new link starts its own subscription attempt budget. The previous
             * link's subscription is gone; anything still counted is stale. */
            s_notif_seen = false;
            s_resub_left = RESUB_TRIES;
            memset(&s.ns_val, 0, 10);
            s.have_pending = false;
            evlog("connected, securing in %d ms", SEC_DELAY_MS);
            /* Take the radio before the pairing exchange: an association attempt
             * started in this window kills the link at 0x3E. */
            wd_conn_ble_link(true);
            ESP_LOGI(TAG, "phone connected, securing shortly");
            ui_toast("Phone connected");
            if (s_watchdog) {
                esp_timer_stop(s_watchdog);
                esp_timer_start_once(s_watchdog, 12ULL * 1000 * 1000);
            }
            if (s_sec_timer) {
                esp_timer_stop(s_sec_timer);
                esp_timer_start_once(s_sec_timer, (uint64_t)SEC_DELAY_MS * 1000);
            }
        } else {
            ESP_LOGW(TAG, "connect failed: %d", event->connect.status);
            advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason %d)", event->disconnect.reason);
        s_last_link_ms = esp_timer_get_time() / 1000;   /* start the slow-adv clock */
        wd_conn_ble_link(false);
        evlog("disconnected reason=0x%02x", event->disconnect.reason);
        ui_toast("Phone disconnected");
        if (s_sec_timer) {
            esp_timer_stop(s_sec_timer);
        }
        if (s_resub_timer) {
            esp_timer_stop(s_resub_timer);
        }
        ui_pair_dismiss();
        s_notif_seen = false;
        s_resub_left = RESUB_TRIES;
        s.state = ST_IDLE;
        s.encrypted = false;
        s.conn = 0;
        s.have_pending = false;
        s.ns_cccd = s.ds_cccd = s.ns_val = s.ds_val = s.cp_val = 0;
        /* the keeper restarts advertising on its next tick */
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        const struct ble_gap_passkey_params *in = &event->passkey.params;
        s_pk_conn = event->passkey.conn_handle;
        if (in->action == BLE_SM_IOACT_NUMCMP) {
            evlog("pairing: confirm %06lu", (unsigned long)in->numcmp);
            ESP_LOGI(TAG, "pairing: confirm %06lu", (unsigned long)in->numcmp);
            ui_pair_prompt(s_pk_conn, (uint32_t)in->numcmp, true);
        } else if (in->action == BLE_SM_IOACT_DISP) {
            /* We display and the phone types, so the code is ours to choose. */
            struct ble_sm_io io = {0};
            uint32_t code = 100000 + (esp_random() % 900000);
            evlog("pairing: show %06lu", (unsigned long)code);
            ESP_LOGI(TAG, "pairing: show %06lu", (unsigned long)code);
            ui_pair_prompt(s_pk_conn, code, false);
            io.action = BLE_SM_IOACT_DISP;
            io.passkey = code;
            ble_sm_inject_io(s_pk_conn, &io);
        } else {
            /* No keypad, no OOB data: refuse rather than fake it. */
            struct ble_sm_io io = {0};
            evlog("pairing: io action %d unsupported", in->action);
            ESP_LOGW(TAG, "pairing: io action %d unsupported", in->action);
            io.action = BLE_SM_IOACT_NUMCMP;
            io.numcmp_accept = 0;
            ble_sm_inject_io(s_pk_conn, &io);
        }
        return 0;
    }

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status == 0) {
            struct ble_gap_conn_desc d;
            bool bonded = ble_gap_conn_find(s.conn, &d) == 0 && d.sec_state.bonded;
            if (s_sec_timer) {
                esp_timer_stop(s_sec_timer);
            }
            ui_pair_dismiss();
            s_bonded = s_bonded || bonded;
            s.encrypted = true;
            evlog("encrypted bonded=%d", bonded);
            ESP_LOGI(TAG, "link encrypted (bonded=%d)", bonded);
            /* The negotiated timeout here kept dying at 0x208 inside a minute, which
             * loses the notification subscription. Ask for 8 s so a few lost packets
             * do not end the link, and record RSSI to tell range from a firmware stall. */
            {
                struct ble_gap_upd_params up = {
                    .itvl_min = 24,             /* 30 ms */
                    .itvl_max = 40,             /* 50 ms */
                    .latency = 0,
                    .supervision_timeout = 800, /* 8 s */
                };
                int rc = ble_gap_update_params(s.conn, &up);
                s_link_slow = false;   /* this is the fast profile; a dark screen re-slows it */
                int8_t rssi = 0;
                int rr = ble_gap_conn_rssi(s.conn, &rssi);
                evlog("link params rc=%d rssi=%d", rc, rr == 0 ? rssi : -999);
            }
            if (bonded) {
                ui_toast("Phone paired");
            }
            /* a fresh link: the old subscription died with it */
            s_notif_seen = false;
            s_resub_left = RESUB_TRIES;
            start_discovery();
        } else {
            /* The phone holds a key we cannot use (or the reverse). Retrying that
             * pair forever is what reads as "it never connects again": drop the
             * stored key so the next attempt is a clean pairing. */
            if (event->enc_change.status == 13 || event->enc_change.status == 2) {
                /* busy: another procedure is mid-flight, not a bad key */
                evlog("encryption busy status=%d, waiting", event->enc_change.status);
                return 0;
            }
            evlog("encryption FAILED status=%d, dropping key", event->enc_change.status);
            ESP_LOGW(TAG, "encryption failed: %d, dropping the stored key",
                     event->enc_change.status);
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(s.conn, &d) == 0) {
                ble_store_util_delete_peer(&d.peer_id_addr);
            }
            s_bonded = false;
            ui_toast("Pairing failed, try again");
            ble_gap_terminate(s.conn, BLE_ERR_AUTH_FAIL);
        }
        return 0;

    case BLE_GAP_EVENT_MTU:
        s.mtu = event->mtu.value;
        ESP_LOGI(TAG, "mtu %u", s.mtu);
        return 0;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint16_t h = event->notify_rx.attr_handle;
        s_notif_seen = true;   /* the subscription is live; stop resubscribing */
        uint8_t buf[512];
        uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
        if (len > sizeof(buf)) {
            len = sizeof(buf);
        }
        if (os_mbuf_copydata(event->notify_rx.om, 0, len, buf) != 0) {
            return 0;
        }
        /* Count raw traffic, not just what parses: a notification on a handle we did
         * not expect used to vanish without a trace. */
        evlog("notify h=%u len=%u ev=%d", h, len, len ? buf[0] : -1);
        if (h == s.ns_val && len >= 8) {
            evlog("ns %02x%02x%02x%02x %02x%02x%02x%02x", buf[0], buf[1], buf[2], buf[3],
                  buf[4], buf[5], buf[6], buf[7]);
        }
        if (h == s.ns_val) {
            on_subscribe(h, buf, len);
        } else if (h == s.ds_val) {
            on_data_source(h, buf, len);
        }
        return 0;
    }

    case BLE_GAP_EVENT_SUBSCRIBE:
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* the phone forgot us: drop the stale bond and let it pair again */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_ADV_COMPLETE:
        /* the keeper picks this up on its next tick */
        s.state = ST_IDLE;
        s.encrypted = false;
        return 0;

    default:
        return 0;
    }
}

/* ---------------- host ---------------- */

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc) {
        ESP_LOGE(TAG, "no usable address: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc) {
        ESP_LOGE(TAG, "address infer: %d", rc);
        return;
    }
    /* s_bonded was only ever set from a live pairing event, so after a restart it
     * read 0 whether or not the store held a key. Ask the store instead: an iPhone
     * keeps its half of the bond across our reboots, and if we have lost ours the
     * phone's encrypted reconnect is refused forever. */
    {
        int own = 0, peer = 0, cccd = 0;
        ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &own);
        ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &peer);
        ble_store_util_count(BLE_STORE_OBJ_TYPE_CCCD, &cccd);
        s_bonded = own > 0;
        evlog("store at boot: our=%d peer=%d cccd=%d bonded=%d", own, peer, cccd, s_bonded);
    }
    advertise();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* Bring the stack up if needed and make sure we are advertising. If a phone is
 * already attached, drop it so a fresh pairing round can start - the disconnect
 * handler advertises again. */
/* A phone that has a cached key the watch no longer holds will connect and then
 * fail to encrypt on every attempt, which reads as "it refuses to connect". This
 * is the reset button for that. */
void wd_ancs_clear_bonds(void)
{
    ble_store_clear();
    s_bonded = false;
    evlog("all bonds cleared");
    ESP_LOGW(TAG, "bond store cleared");
    if (s.state < ST_CONNECTED) {
        advertise();
    }
}

/* Drop just the connected peer's key. A full clear is the wrong tool when one
 * phone has gone bad: it also throws away a second phone that still works. */
void wd_ancs_passkey_answer(bool accept)
{
    if (s_pk_conn == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    struct ble_sm_io io = {0};
    io.action = BLE_SM_IOACT_NUMCMP;
    io.numcmp_accept = accept ? 1 : 0;
    evlog("pairing: %s", accept ? "confirmed" : "rejected");
    ESP_LOGI(TAG, "pairing: %s", accept ? "confirmed" : "rejected");
    ble_sm_inject_io(s_pk_conn, &io);
    s_pk_conn = BLE_HS_CONN_HANDLE_NONE;
}

void wd_ancs_forget_peer(void)
{
    if (s.conn) {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(s.conn, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);
            evlog("forgot the connected peer's bond");
            ble_gap_terminate(s.conn, BLE_ERR_AUTH_FAIL);
            return;
        }
    }
    wd_ancs_clear_bonds();
}

/* Stop advertising while something else needs the radio (a Wi-Fi scan), then put it
 * back. Coexistence preference alone is not reliable: with advertising up a scan
 * still comes back empty often enough to look like a dead radio. */
static bool s_adv_paused;

void wd_ancs_adv_pause(bool pause)
{
    if (pause) {
        /* Once a phone is bonded it may reconnect at any moment, and a watch that
         * stops advertising for a scan is a watch the phone cannot find. Wi-Fi can
         * retry a scan; a failed reconnect costs the user their notifications. */
        if (s_bonded) {
            return;
        }
        if (s.state == ST_ADVERTISING) {
            ble_gap_adv_stop();
            s_adv_paused = true;
            s_pause_ms = esp_timer_get_time() / 1000;
            ESP_LOGI(TAG, "advertising paused for the radio");
        }
    } else if (s_adv_paused) {
        s_adv_paused = false;
        if (s.state < ST_CONNECTED) {
            advertise();
        }
    }
}

esp_err_t wd_ancs_pair_now(void)
{
    if (!s_running) {
        return wd_ancs_start();
    }
    if (s.conn) {
        ble_gap_terminate(s.conn, BLE_ERR_REM_USER_CONN_TERM);
        return ESP_OK;
    }
    if (s.state != ST_ADVERTISING) {
        advertise();
    }
    return ESP_OK;
}

esp_err_t wd_ancs_start(void)
{
    if (s_running) {
        return ESP_OK;
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    /* Pebble's pairing, and the reason a phone treats it as an accessory worth
     * sharing notifications with: LE Secure Connections, MITM required, and
     * display-yes/no so the six digits are confirmed on the glass. Just Works
     * (no_io, mitm=0) bonds perfectly well but proves nothing about the peer. */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_YES_NO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;    /* authenticated: numeric comparison on the glass */
    /* Secure Connections, not legacy. Legacy was chosen after one BlueZ run stalled,
     * but iOS answers nothing on a legacy-only Security Request: the phone connected,
     * received our request (rc=0 on the air) and hung up 25 s later without sending a
     * single SMP packet. Every reference implementation asks for SC. */
    ble_hs_cfg.sm_sc = 1;
    /* Without this the stack has no bond store: iOS asks to pair, the SMP keys
     * have nowhere to persist, and the link never becomes encrypted, which is
     * exactly what ANCS needs before it will hand over notifications. */
    ble_store_config_init();

    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("Watch");
    /* Peripheral services: without a populated GATT database iOS lists the watch
     * in Settings but offers no notification sharing at all. Must be registered
     * before the host task starts. */
    wd_gatt_init();

    if (!s_watchdog) {
        esp_timer_create_args_t ta = {.callback = watchdog_cb, .name = "ancs_wd"};
        esp_timer_create(&ta, &s_watchdog);
    }
    if (!s_resub_timer) {
        esp_timer_create_args_t ta = {.callback = resub_cb, .name = "ancs_resub"};
        esp_timer_create(&ta, &s_resub_timer);
    }
    if (!s_sec_timer) {
        esp_timer_create_args_t ta = {.callback = sec_timer_cb, .name = "ancs_sec"};
        esp_timer_create(&ta, &s_sec_timer);
    }
    if (!s_cccd_timer) {
        esp_timer_create_args_t ta = {.callback = cccd_check_cb, .name = "ancs_cccd"};
        esp_timer_create(&ta, &s_cccd_timer);
    }
    if (!s_adv_timer) {
        esp_timer_create_args_t ta = {.callback = adv_keeper_cb, .name = "ancs_adv"};
        esp_timer_create(&ta, &s_adv_timer);
        esp_timer_start_periodic(s_adv_timer, 2ULL * 1000 * 1000);
    }
    nimble_port_freertos_init(host_task);
    s_running = true;
    evlog("host started, name=%s bonded=%d", s_name, s_bonded);
    ESP_LOGI(TAG, "ancs started");
    return ESP_OK;
}

void wd_ancs_stop(void)
{
    if (!s_running) {
        return;
    }
    ble_gap_adv_stop();
    if (s.conn) {
        ble_gap_terminate(s.conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    nimble_port_stop();
    nimble_port_deinit();
    s_running = false;
    s.state = ST_IDLE;
    s_last_link_ms = esp_timer_get_time() / 1000;
    ESP_LOGI(TAG, "ancs stopped");
}