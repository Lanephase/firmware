#include "lp_ble.h"
#include "platform.h"
#include "sdkconfig.h"
#include "ui/ui.h"
#include "settings.h"

#include <stdbool.h>
#include <string.h>
#include <stdatomic.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "lp_nvs.h"
#include "nvs.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define LP_BLE_DEVICE_NAME "Lanephase"
#define LP_BLE_INVALID_CONN_HANDLE 0xffffu
#define LP_BLE_MAX_BONDS 2
#define LP_BLE_ENROLLMENT_WINDOW_US (30LL * 1000LL * 1000LL)
#define LP_BLE_FRAME_HEADER_LEN 32u
#define LP_BLE_FRAME_TRAILER_LEN 4u
#define LP_BLE_COBS_OVERHEAD(len) (((len) / 254u) + 1u)
#define LP_BLE_MAX_DECODED_LEN \
    (LP_BLE_FRAME_HEADER_LEN + CONFIG_LP_MAX_PACKET_BYTES + LP_BLE_FRAME_TRAILER_LEN)
#define LP_BLE_MAX_WRITE_LEN \
    (LP_BLE_MAX_DECODED_LEN + LP_BLE_COBS_OVERHEAD(LP_BLE_MAX_DECODED_LEN) + 1u)
#define LP_BLE_TX_QUEUE_DEPTH CONFIG_LP_BLE_OUTPUT_SLOTS
#define LP_BLE_NOTIFY_MAX 512u

enum enrollment_mode {
    ENROLLMENT_CLOSED,
    ENROLLMENT_ON_STARTUP,
    ENROLLMENT_ON_TOUCH,
    ENROLLMENT_OVER_USB,
};

typedef struct {
    uint16_t conn_handle;
    uint32_t epoch;
    uint16_t len;
    bool control;
    uint8_t data[LP_BLE_MAX_WRITE_LEN + 1];
} ble_tx_slot_t;

/* ESP-IDF's NimBLE examples expose the persistent-store initializer this way. */
void ble_store_config_init(void);

/* UUID strings as hosts see them:
 * service:  6e400001-b5a3-f393-e0a9-e50e24dcca9e
 * RX/write: 6e400002-b5a3-f393-e0a9-e50e24dcca9e
 * TX/notify:6e400003-b5a3-f393-e0a9-e50e24dcca9e
 *
 * NimBLE's BLE_UUID128_INIT takes bytes in little-endian wire order.
 */
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
static const ble_uuid128_t rx_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
static const ble_uuid128_t tx_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

// Encrypted owner-only settings, separate from the CTG1 request stream.
static const ble_uuid128_t settings_uuid = BLE_UUID128_INIT(
    0x7d, 0x4f, 0x5c, 0x80, 0x6f, 0x4e, 0x19, 0xb5,
    0xf3, 0x4e, 0x7f, 0xf9, 0x02, 0x00, 0x50, 0x4c);
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
static const ble_uuid128_t settings_extension_uuid = BLE_UUID128_INIT(
    0x7d, 0x4f, 0x5c, 0x80, 0x6f, 0x4e, 0x19, 0xb5,
    0xf3, 0x4e, 0x7f, 0xf9, 0x03, 0x00, 0x50, 0x4c);
static uint8_t settings_extension;
#endif

static lp_ble_rx_callback_t rx_callback;
static QueueHandle_t tx_free_queue;
static QueueHandle_t tx_capture_queue;
static QueueHandle_t tx_control_queue;
static TaskHandle_t tx_task_handle;
static EXT_RAM_BSS_ATTR ble_tx_slot_t tx_slots[LP_BLE_TX_QUEUE_DEPTH];
static uint16_t tx_value_handle;
static _Atomic uint16_t conn_handle = LP_BLE_INVALID_CONN_HANDLE;
static _Atomic bool notify_enabled;
static _Atomic bool link_secured;
static _Atomic bool owner_authenticated;
static enum enrollment_mode enrollment_mode;
static bool startup_enrollment_checked;
static bool owner_store_ready;
static bool owner_valid;
static ble_addr_t owner;
static _Atomic bool host_ready;
static int64_t enrollment_deadline_us;
static uint16_t enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
static uint8_t own_addr_type;

static bool advertise(void);
static void enroll_on_host(struct ble_npl_event *event);
static void arm_enrollment(enum enrollment_mode mode);
static struct ble_npl_event enroll_event;
static struct ble_npl_event touch_open_event, touch_cancel_event;
static struct ble_npl_callout enrollment_timer;
static bool display_passkey, local_enrollment, pairing_failed, pairing_expired, usb_enrollment;
static uint32_t enrollment_passkey;
static uint32_t comparison_sequence, pending_comparison;
static bool comparison_approved;
static struct ble_npl_event comparison_event;
static _Atomic uint32_t comparison_reply;

static void clear_comparison(void)
{
    enrollment_passkey = 0u;
    pending_comparison = 0;
    comparison_approved = false;
}
static _Atomic uint32_t connection_epoch;
static _Atomic uint32_t tx_bytes_total;
static _Atomic uint32_t tx_notifications_total;
static _Atomic uint32_t tx_notify_failures_total;
static _Atomic uint32_t tx_capture_packets_total;
static _Atomic uint32_t current_mtu = 23;
static _Atomic uint32_t current_conn_interval;
static _Atomic uint32_t current_conn_latency;
static _Atomic uint32_t current_supervision_timeout;
static _Atomic uint32_t current_tx_phy;
static _Atomic uint32_t current_rx_phy;
void lp_rs_enroll_done(int32_t status);
void lp_platform_ble_disconnected(void);

static void refresh_link_stats(uint16_t handle)
{
    struct ble_gap_conn_desc desc;
    if (handle == LP_BLE_INVALID_CONN_HANDLE) return;
    if (ble_gap_conn_find(handle, &desc) == 0) {
        atomic_store(&current_conn_interval, desc.conn_itvl);
        atomic_store(&current_conn_latency, desc.conn_latency);
        atomic_store(&current_supervision_timeout, desc.supervision_timeout);
    }
    /* Do not issue HCI LE Read PHY from GAP callbacks just for diagnostics.
     * On the ESP32-C5 this adds control traffic while Wi-Fi and a high-rate
     * notification stream are active and can contribute to supervision
     * timeouts. Hosts already report the negotiated PHY. Keep the
     * firmware-side PHY fields at 0 (unknown) until we have a passive source. */
}

static void clear_link_stats(void)
{
    atomic_store(&current_mtu, 23);
    atomic_store(&current_conn_interval, 0);
    atomic_store(&current_conn_latency, 0);
    atomic_store(&current_supervision_timeout, 0);
    atomic_store(&current_tx_phy, 0);
    atomic_store(&current_rx_phy, 0);
}

static void request_fast_connection(uint16_t handle)
{
    const struct ble_gap_upd_params params = {
        .itvl_min = 6,  /* 7.5 ms */
        .itvl_max = 12, /* 15 ms */
        .latency = 0,
        .supervision_timeout = 400,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    (void)ble_gap_update_params(handle, &params);
}

static bool peer_is_bonded(const ble_addr_t *peer_id_addr)
{
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int num_peers = 0;
    if (ble_store_util_bonded_peers(peers, &num_peers, LP_BLE_MAX_BONDS) != 0) return false;
    for (int i = 0; i < num_peers; ++i) {
        if (ble_addr_cmp(&peers[i], peer_id_addr) == 0) return true;
    }
    return false;
}

static bool enrollment_pending(void)
{
    return enrollment_mode != ENROLLMENT_CLOSED ||
           enrollment_conn_handle != LP_BLE_INVALID_CONN_HANDLE;
}

/* Source of truth stays on the NimBLE host; the UI receives a copy. */
static void publish_pairing(void)
{
    lp_ui_pairing_t ui = {
        .local_pairing = local_enrollment && !(enrollment_pending() && usb_enrollment),
        .deadline_ms = (uint32_t)(enrollment_deadline_us / 1000),
        .numeric = local_enrollment,
        .comparison_token = pending_comparison,
        .passkey = enrollment_passkey,
    };
    if (!owner_store_ready) ui.link = LP_LINK_ERROR;
    else if (link_secured) ui.link = LP_LINK_CONNECTED;
    else if (enrollment_pending()) {
        ui.code_visible = display_passkey && !comparison_approved;
        ui.link = !ui.code_visible && conn_handle == LP_BLE_INVALID_CONN_HANDLE ?
                  LP_LINK_USB_OPEN : LP_LINK_PAIRING;
    } else if (conn_handle != LP_BLE_INVALID_CONN_HANDLE) ui.link = LP_LINK_SECURING;
    else if (owner_valid) ui.link = LP_LINK_WAITING;
    else if (!local_enrollment) ui.link = LP_LINK_USB_REQUIRED;
    else if (pairing_expired) ui.link = LP_LINK_EXPIRED;
    else if (pairing_failed) ui.link = LP_LINK_FAILED;
    else ui.link = LP_LINK_READY;
    lp_ui_pairing_changed(ui);
}

static void cancel_enrollment(bool expired)
{
    const uint16_t attempt = enrollment_conn_handle;
    enrollment_mode = ENROLLMENT_CLOSED;
    enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
    clear_comparison();
    pairing_failed = false;
    pairing_expired = expired;
    ble_npl_callout_stop(&enrollment_timer);
    if (attempt != LP_BLE_INVALID_CONN_HANDLE) {
        (void)ble_gap_terminate(attempt, BLE_ERR_REM_USER_CONN_TERM);
    }
    publish_pairing();
}

static void on_enrollment_timeout(struct ble_npl_event *event)
{
    (void)event;
    if (!enrollment_pending()) return;
    /* NPL ticks may expire early, or belong to the preceding QR window. */
    int64_t remaining = enrollment_deadline_us - esp_timer_get_time();
    if (remaining <= 0) {
        cancel_enrollment(true);
    } else {
        uint32_t delay = (uint32_t)((remaining + 999) / 1000);
        ble_npl_time_t ticks = ble_npl_time_ms_to_ticks32(delay);
        (void)ble_npl_callout_reset(&enrollment_timer, ticks ? ticks : 1);
    }
}

/* Only the host task answers SMP. A tap belongs to one particular prompt,
 * even when a later connection reuses the same controller handle. */
static void on_comparison(struct ble_npl_event *event)
{
    (void)event;
    uint32_t reply = atomic_exchange(&comparison_reply, 0);
    uint16_t handle = enrollment_conn_handle;
    if (!pending_comparison || (reply >> 1) != pending_comparison ||
        handle == LP_BLE_INVALID_CONN_HANDLE || handle != conn_handle) return;
    if (esp_timer_get_time() >= enrollment_deadline_us) {
        cancel_enrollment(true);
        return;
    }
    pending_comparison = 0;
    comparison_approved = (reply & 1u) != 0;
    struct ble_sm_io input = {
        .action = BLE_SM_IOACT_NUMCMP, .numcmp_accept = comparison_approved,
    };
    if (ble_sm_inject_io(handle, &input) != 0 || !input.numcmp_accept) {
        cancel_enrollment(false);
        return;
    }
    publish_pairing();
}

void lp_ble_compare(uint32_t token, bool accept)
{
    uint32_t empty = 0;
    if (!token || !lp_ble_host_ready() ||
        !atomic_compare_exchange_strong(&comparison_reply, &empty, (token << 1) | accept)) return;
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &comparison_event);
}

static void on_touch_open(struct ble_npl_event *event)
{
    (void)event;
    if (!local_enrollment || !owner_store_ready || owner_valid || enrollment_pending() ||
        conn_handle != LP_BLE_INVALID_CONN_HANDLE) return;
    /* Never delete a prior bond or disconnect an existing owner through touch. */
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, LP_BLE_MAX_BONDS) != 0 || count) return;
    arm_enrollment(ENROLLMENT_ON_TOUCH);
}

static void on_touch_cancel(struct ble_npl_event *event)
{
    (void)event;
    if (local_enrollment && !owner_valid && enrollment_pending() && !usb_enrollment) {
        cancel_enrollment(false);
    }
}

void lp_ble_local_enrollment(bool open)
{
    if (!lp_ble_host_ready() || !lp_ui_has_input()) return;
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), open ? &touch_open_event : &touch_cancel_event);
}

static void arm_enrollment(enum enrollment_mode mode)
{
    enrollment_deadline_us = esp_timer_get_time() + LP_BLE_ENROLLMENT_WINDOW_US;
    enrollment_mode = mode;
    usb_enrollment = mode == ENROLLMENT_OVER_USB;
    pairing_failed = pairing_expired = false;
    clear_comparison();
    if (display_passkey && !local_enrollment) {
        uint32_t random;
        do { random = esp_random(); } while (random >= UINT32_MAX - (UINT32_MAX % 1000000u));
        enrollment_passkey = random % 1000000u;
    }
    (void)ble_npl_callout_reset(&enrollment_timer, ble_npl_time_ms_to_ticks32(30000));
    publish_pairing();
}

static enum enrollment_mode take_enrollment(void)
{
    const enum enrollment_mode mode = enrollment_mode;
    if (mode != ENROLLMENT_CLOSED && esp_timer_get_time() > enrollment_deadline_us) {
        cancel_enrollment(true);
        return ENROLLMENT_CLOSED;
    }
    enrollment_mode = ENROLLMENT_CLOSED;
    return mode;
}

static esp_err_t save_owner(const ble_addr_t *peer)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LP_NVS_OWNER_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, LP_NVS_OWNER_PEER, peer, sizeof(*peer));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        owner = *peer;
        owner_valid = peer->type != UINT8_MAX;
    }
    return err;
}

static void load_owner(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LP_NVS_OWNER_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t length = sizeof(owner);
        err = nvs_get_blob(handle, LP_NVS_OWNER_PEER, &owner, &length);
        nvs_close(handle);
        if (err == ESP_OK) {
            owner_store_ready = length == sizeof(owner);
            owner_valid = owner_store_ready && owner.type != UINT8_MAX && peer_is_bonded(&owner);
            return;
        }
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) return;

    /* A single legacy bond has an unambiguous owner. Multiple bonds require
     * an explicit USB enrollment; never choose one by storage order. */
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, LP_BLE_MAX_BONDS) != 0) return;
    const ble_addr_t unowned = { .type = UINT8_MAX };
    owner_store_ready = save_owner(count == 1 ? &peers[0] : &unowned) == ESP_OK;
}

static int delete_other_bonds(const ble_addr_t *retained_peer)
{
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int num_peers = 0;
    int rc = ble_store_util_bonded_peers(peers, &num_peers, LP_BLE_MAX_BONDS);
    if (rc != 0) return rc;
    for (int i = 0; i < num_peers; ++i) {
        if (retained_peer == NULL || ble_addr_cmp(&peers[i], retained_peer) != 0) {
            rc = ble_store_util_delete_peer(&peers[i]);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

static int settings_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr;
    const bool extended = arg != NULL;
    if (conn != conn_handle || !link_secured || !owner_valid || !notify_enabled)
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t bytes[LP_SETTINGS_EXTENSION_READ_SIZE];
        if (!(extended ? lp_settings_read_extension(bytes) : lp_settings_read(bytes)))
            return BLE_ATT_ERR_UNLIKELY;
        const uint16_t length = extended ? LP_SETTINGS_EXTENSION_READ_SIZE : LP_SETTINGS_SIZE;
        return os_mbuf_append(ctx->om, bytes, length) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint8_t bytes[LP_SETTINGS_EXTENSION_WRITE_SIZE];
    uint16_t n = 0;
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || OS_MBUF_PKTLEN(ctx->om) > sizeof(bytes) ||
        ble_hs_mbuf_to_flat(ctx->om, bytes, sizeof(bytes), &n))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    const bool ok = extended ? lp_settings_write_extension(bytes, n) : lp_settings_write(bytes, n);
    return ok ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static int gatt_access(uint16_t connection_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR ||
        ble_uuid_cmp(ctxt->chr->uuid, &rx_uuid.u) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0) return 0;

    uint8_t buffer[512];
    if (len > sizeof(buffer)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    uint16_t copied = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buffer, sizeof(buffer), &copied) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (!link_secured || connection_handle != conn_handle) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (!notify_enabled || !rx_callback) return BLE_ATT_ERR_UNLIKELY;
    if (!rx_callback(buffer, copied))
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    return 0;
}

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &service_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &rx_uuid.u,
                .access_cb = gatt_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                         BLE_GATT_CHR_F_WRITE_ENC,
            },
            {
                .uuid = &tx_uuid.u,
                .access_cb = gatt_access,
                .val_handle = &tx_value_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {
                .uuid = &settings_uuid.u,
                .access_cb = settings_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
#if CONFIG_LP_WAVESHARE_147_STATUS_LIGHT
            {
                .uuid = &settings_extension_uuid.u,
                .access_cb = settings_access,
                .arg = &settings_extension,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
#endif
            { 0 },
        },
    },
    { 0 },
};

// Host task only. Invalidate commands even when a handle is reused.
static void invalidate_session(void)
{
    owner_authenticated = false;
    notify_enabled = false;
    atomic_fetch_add(&connection_epoch, 1);
    lp_platform_ble_disconnected();
    if (tx_task_handle != NULL) xTaskNotifyGive(tx_task_handle);
}

static void on_reset(int reason)
{
    (void)reason;
    host_ready = false;
    link_secured = false;
    conn_handle = LP_BLE_INVALID_CONN_HANDLE;
    enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
    clear_comparison();
    enrollment_mode = ENROLLMENT_CLOSED;
    invalidate_session();
    clear_link_stats();
    publish_pairing();
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    struct ble_gap_conn_desc desc;
    int rc;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status != 0) {
            advertise();
            return 0;
        }

        conn_handle = event->connect.conn_handle;
        notify_enabled = false;
        link_secured = false;
        rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
        if (rc != 0) {
            (void)ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        refresh_link_stats(event->connect.conn_handle);

        const enum enrollment_mode mode = take_enrollment();
        /* Existing bonds remain usable; require passkey authentication only
         * when opening a new enrollment on display-enabled development units. */
        ble_hs_cfg.sm_mitm = display_passkey && mode != ENROLLMENT_CLOSED;
        if (mode == ENROLLMENT_OVER_USB) {
            /* The USB enrollment client drives SMP through the host's bonding call
             * and may be recovering a stale bond for a known peer. */
            enrollment_conn_handle = event->connect.conn_handle;
            publish_pairing();
            return 0;
        }

        const bool start_pairing = mode == ENROLLMENT_ON_STARTUP || mode == ENROLLMENT_ON_TOUCH;
        if (start_pairing ||
            (owner_valid && ble_addr_cmp(&owner, &desc.peer_id_addr) == 0 &&
             peer_is_bonded(&desc.peer_id_addr))) {
            /* Request pairing for a fresh device, or restore security for the
             * stored owner. A central only needs to connect on first use. */
            if (start_pairing) enrollment_conn_handle = event->connect.conn_handle;
            publish_pairing();
            rc = ble_gap_security_initiate(event->connect.conn_handle);
            if (rc == 0 || (start_pairing && rc == BLE_HS_EALREADY)) return 0;
        }

        (void)ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        const uint16_t handle = event->passkey.conn_handle;
        if (!display_passkey || handle != enrollment_conn_handle ||
            event->passkey.params.action != (local_enrollment ? BLE_SM_IOACT_NUMCMP : BLE_SM_IOACT_DISP) ||
            pending_comparison || comparison_approved ||
            esp_timer_get_time() > enrollment_deadline_us) {
            (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        if (local_enrollment) {
            if (++comparison_sequence > (UINT32_MAX >> 1)) comparison_sequence = 1;
            pending_comparison = comparison_sequence;
            enrollment_passkey = event->passkey.params.numcmp;
            enrollment_deadline_us = esp_timer_get_time() + LP_BLE_ENROLLMENT_WINDOW_US;
            (void)ble_npl_callout_reset(&enrollment_timer, ble_npl_time_ms_to_ticks32(30000));
            publish_pairing();
            return 0;
        }
        struct ble_sm_io input = { .action = BLE_SM_IOACT_DISP, .passkey = enrollment_passkey };
        if (ble_sm_inject_io(handle, &input) != 0) {
            (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status != 0) {
            link_secured = false;
            (void)ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        rc = ble_gap_conn_find(event->enc_change.conn_handle, &desc);
        if (rc != 0 || !desc.sec_state.encrypted || !desc.sec_state.bonded) {
            link_secured = false;
            (void)ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        if (enrollment_conn_handle == event->enc_change.conn_handle) {
            /* Authorize only the committed identity. A failed cleanup cannot
             * grant a previous bond access and is retried at USB enrollment. */
            if ((local_enrollment && !comparison_approved) ||
                (display_passkey && !desc.sec_state.authenticated) ||
                esp_timer_get_time() > enrollment_deadline_us ||
                !peer_is_bonded(&desc.peer_id_addr) || save_owner(&desc.peer_id_addr) != ESP_OK) {
                (void)ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }
            (void)delete_other_bonds(&owner);
        }
        enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
        if (!owner_valid || ble_addr_cmp(&owner, &desc.peer_id_addr) != 0) {
            link_secured = false;
            (void)ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        owner_authenticated = desc.sec_state.authenticated;
        link_secured = true;
        clear_comparison();
        ble_npl_callout_stop(&enrollment_timer);
        publish_pairing();
        refresh_link_stats(event->enc_change.conn_handle);
        request_fast_connection(event->enc_change.conn_handle);
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (event->conn_update.status == 0) refresh_link_stats(event->conn_update.conn_handle);
        return 0;

    case BLE_GAP_EVENT_MTU:
        if (event->mtu.conn_handle == conn_handle) atomic_store(&current_mtu, event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        /* No active PHY query here; see refresh_link_stats(). */
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* Preserve the active owner's keys if a replacement attempt fails. */
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_DISCONNECT:
        link_secured = false;
        conn_handle = LP_BLE_INVALID_CONN_HANDLE;
        invalidate_session();
        if (enrollment_conn_handle != LP_BLE_INVALID_CONN_HANDLE) {
            pairing_failed = true;
            clear_comparison();
            ble_npl_callout_stop(&enrollment_timer);
        }
        enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
        publish_pairing();
        clear_link_stats();
        advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == tx_value_handle &&
            event->subscribe.conn_handle == conn_handle) {
            const bool enabled = event->subscribe.cur_notify != 0;
            if (enabled) notify_enabled = true;
            else if (notify_enabled) invalidate_session();
        }
        return 0;

    case BLE_GAP_EVENT_NOTIFY_TX:
        if (tx_task_handle != NULL) xTaskNotifyGive(tx_task_handle);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    default:
        return 0;
    }
}

static bool advertise(void)
{
    struct ble_hs_adv_fields adv_fields = {0};
    adv_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv_fields.uuids128 = (ble_uuid128_t *)&service_uuid;
    adv_fields.num_uuids128 = 1;
    adv_fields.uuids128_is_complete = 1;
    if (ble_gap_adv_set_fields(&adv_fields) != 0) return false;

    struct ble_hs_adv_fields rsp_fields = {0};
    const char *name = ble_svc_gap_device_name();
    rsp_fields.name = (uint8_t *)name;
    rsp_fields.name_len = strlen(name);
    rsp_fields.name_is_complete = 1;
    if (ble_gap_adv_rsp_set_fields(&rsp_fields) != 0) return false;

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    return ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL) == 0;
}

static void on_sync(void)
{
    if (ble_hs_util_ensure_addr(0) != 0) return;
    if (ble_hs_id_infer_auto(0, &own_addr_type) != 0) return;
    if (!startup_enrollment_checked) {
        startup_enrollment_checked = true;
        if (lp_settings_forgetting()) {
            const ble_addr_t unowned = { .type = UINT8_MAX };
            owner_store_ready = delete_other_bonds(NULL) == 0 &&
                                save_owner(&unowned) == ESP_OK && lp_settings_forgot();
        } else {
            load_owner();
        }
#if CONFIG_LP_AUTO_PAIR_UNOWNED
        ble_addr_t peers[LP_BLE_MAX_BONDS];
        int num_peers = 0;
        /* A host resync must not reopen the window. A store error must not be
         * treated as an empty store. */
        if (owner_store_ready && !owner_valid && enrollment_mode == ENROLLMENT_CLOSED &&
            ble_store_util_bonded_peers(peers, &num_peers, LP_BLE_MAX_BONDS) == 0 && num_peers == 0) {
            // Touch devices start their full window after language selection.
            if (!lp_ui_needs_language()) arm_enrollment(ENROLLMENT_ON_STARTUP);
        }
#endif
    }
    atomic_store(&host_ready, advertise() && owner_store_ready);
    publish_pairing();
}

bool lp_ble_host_ready(void) { return atomic_load(&host_ready); }

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static bool take_next_tx_slot(uint8_t *slot_index)
{
    if (xQueueReceive(tx_control_queue, slot_index, 0) == pdTRUE) return true;
    return xQueueReceive(tx_capture_queue, slot_index, 0) == pdTRUE;
}

static void release_tx_slot(uint8_t slot_index)
{
    (void)xQueueSend(tx_free_queue, &slot_index, portMAX_DELAY);
}

static bool slot_matches_link(const ble_tx_slot_t *slot)
{
    return conn_handle == slot->conn_handle && notify_enabled && link_secured &&
           slot->epoch == atomic_load(&connection_epoch);
}

static void tx_task(void *param)
{
    (void)param;
    uint8_t slot_index = 0;
    size_t slot_offset = 0;
    bool have_slot = false;
    uint8_t notify[LP_BLE_NOTIFY_MAX];

    for (;;) {
        if (!have_slot) {
            if (!take_next_tx_slot(&slot_index)) {
                (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            }
            slot_offset = 0;
            have_slot = true;
        }

        ble_tx_slot_t *slot = &tx_slots[slot_index];
        if (!slot_matches_link(slot)) {
            release_tx_slot(slot_index);
            have_slot = false;
            continue;
        }

        const uint16_t mtu = ble_att_mtu(slot->conn_handle);
        size_t chunk_max = mtu > 3 ? (size_t)(mtu - 3) : 20u;
        if (chunk_max > sizeof(notify)) chunk_max = sizeof(notify);

        size_t notify_len = 0;
        uint32_t completed_capture_records = 0;
        uint16_t notify_handle = slot->conn_handle;
        uint32_t notify_epoch = slot->epoch;

        /* CTG1 is a byte stream, so one ATT notification may contain several
         * complete frames (and may split a large frame). Filling the MTU this
         * way substantially reduces GATT and host callback overhead for the
         * common case of small CAM/SPATEM packets. */
        while (notify_len < chunk_max && have_slot) {
            slot = &tx_slots[slot_index];
            // Keep a newly dequeued session's first record for the next batch.
            if (slot->conn_handle != notify_handle || slot->epoch != notify_epoch) break;
            if (!slot_matches_link(slot)) {
                release_tx_slot(slot_index);
                have_slot = false;
                break;
            }

            const size_t remaining = slot->len - slot_offset;
            const size_t available = chunk_max - notify_len;
            const size_t copy_len = remaining < available ? remaining : available;
            memcpy(notify + notify_len, slot->data + slot_offset, copy_len);
            notify_len += copy_len;
            slot_offset += copy_len;

            if (slot_offset == slot->len) {
                if (!slot->control) completed_capture_records++;
                release_tx_slot(slot_index);
                have_slot = false;
                slot_offset = 0;
                if (notify_len < chunk_max && take_next_tx_slot(&slot_index)) {
                    have_slot = true;
                }
            }
        }

        if (notify_len == 0) continue;

        bool sent = false;
        const int64_t retry_started = esp_timer_get_time();
        for (;;) {
            if (conn_handle != notify_handle || !notify_enabled || !link_secured ||
                notify_epoch != atomic_load(&connection_epoch)) break;

            struct os_mbuf *om = ble_hs_mbuf_from_flat(notify, notify_len);
            const int rc = om == NULL ? BLE_HS_ENOMEM :
                ble_gatts_notify_custom(notify_handle, tx_value_handle, om);
            if (rc == 0) {
                atomic_fetch_add(&tx_notifications_total, 1);
                atomic_fetch_add(&tx_bytes_total, (uint32_t)notify_len);
                if (completed_capture_records != 0) {
                    atomic_fetch_add(&tx_capture_packets_total, completed_capture_records);
                }
                sent = true;
                break;
            }
            if (rc != BLE_HS_ENOMEM) {
                (void)ble_gap_terminate(notify_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }

            /* A completion notification normally wakes us immediately when
             * NimBLE frees mbufs. New output also wakes this task, so retrying
             * is event-driven rather than polling. */
            if (esp_timer_get_time() - retry_started >= 1000000) {
                (void)ble_gap_terminate(notify_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        }

        if (!sent) atomic_fetch_add(&tx_notify_failures_total, 1);

        /* If a failed notification contained the first bytes of a large frame,
         * discard that remainder. Continuing it would create a syntactically
         * valid but corrupt stream if the link stays up long enough to dequeue
         * more data before termination completes. */
        if (!sent && have_slot && slot_offset != 0) {
            release_tx_slot(slot_index);
            have_slot = false;
            slot_offset = 0;
        }
    }
}

bool lp_ble_short_id(char out[8])
{
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK) return false;
    snprintf(out, 8, "LP-%02X%02X", mac[4], mac[5]);
    return true;
}

esp_err_t lp_ble_init(lp_ble_rx_callback_t callback)
{
    rx_callback = callback;
    tx_free_queue = xQueueCreate(LP_BLE_TX_QUEUE_DEPTH, sizeof(uint8_t));
    tx_capture_queue = xQueueCreate(LP_BLE_TX_QUEUE_DEPTH, sizeof(uint8_t));
    tx_control_queue = xQueueCreate(LP_BLE_TX_QUEUE_DEPTH, sizeof(uint8_t));
    if (tx_free_queue == NULL || tx_capture_queue == NULL || tx_control_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (uint8_t i = 0; i < LP_BLE_TX_QUEUE_DEPTH; ++i) {
        if (xQueueSend(tx_free_queue, &i, 0) != pdTRUE) return ESP_FAIL;
    }

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    ble_npl_event_init(&enroll_event, enroll_on_host, NULL);
    ble_npl_event_init(&comparison_event, on_comparison, NULL);
    ble_npl_event_init(&touch_open_event, on_touch_open, NULL);
    ble_npl_event_init(&touch_cancel_event, on_touch_cancel, NULL);
    ble_npl_callout_init(&enrollment_timer, nimble_port_get_dflt_eventq(), on_enrollment_timeout, NULL);
#if !CONFIG_SECURE_BOOT
    display_passkey = lp_ui_has_display();
    local_enrollment = display_passkey && lp_ui_has_input();
#endif

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    /* Keep NimBLE from evicting the active owner on store pressure. */
    ble_hs_cfg.store_status_cb = NULL;
    ble_hs_cfg.sm_io_cap = local_enrollment ? BLE_HS_IO_DISPLAY_YESNO :
                           display_passkey ? BLE_HS_IO_DISPLAY_ONLY : BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    const char *name = LP_BLE_DEVICE_NAME;
    static char display_name[24];
    char id[8];
    if (lp_ble_short_id(id)) {
        snprintf(display_name, sizeof(display_name), LP_BLE_DEVICE_NAME " %s", id);
        name = display_name;
    }
    int rc = ble_svc_gap_device_name_set(name);
    if (rc != 0) return ESP_FAIL;
    rc = ble_gatts_count_cfg(services);
    if (rc != 0) return ESP_FAIL;
    rc = ble_gatts_add_svcs(services);
    if (rc != 0) return ESP_FAIL;

    ble_store_config_init();
    if (xTaskCreate(tx_task, "lp_ble_tx", 4096, NULL, 3, &tx_task_handle) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

void lp_ble_begin_enrollment(void)
{
    // Enrollment and all bond-store operations run on the NimBLE host task.
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &enroll_event);
}

static void enroll_on_host(struct ble_npl_event *event)
{
    (void)event;
    if (!owner_store_ready || delete_other_bonds(owner_valid ? &owner : NULL) != 0) {
        lp_rs_enroll_done(ESP_FAIL);
        return;
    }
    link_secured = false;
    invalidate_session();
    if (conn_handle != LP_BLE_INVALID_CONN_HANDLE) {
        (void)ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
    arm_enrollment(ENROLLMENT_OVER_USB);
    lp_rs_enroll_done(ESP_OK);
}

uint32_t lp_ble_epoch(void) { return atomic_load(&connection_epoch); }

bool lp_ble_session_ready(uint32_t epoch)
{
    return link_secured && notify_enabled && conn_handle != LP_BLE_INVALID_CONN_HANDLE &&
           epoch == lp_ble_epoch();
}

bool lp_ble_credential_ready(uint32_t epoch)
{
    return lp_ble_session_ready(epoch) && owner_authenticated;
}

static bool write_for_epoch(const uint8_t *data, size_t len, bool control, uint32_t epoch)
{
    const uint16_t handle = conn_handle;
    if (data == NULL || len == 0 || len > LP_BLE_MAX_WRITE_LEN ||
        handle == LP_BLE_INVALID_CONN_HANDLE || !lp_ble_session_ready(epoch)) return false;

    uint8_t slot_index;
    if ((!control && uxQueueMessagesWaiting(tx_free_queue) <= LP_OUTPUT_CONTROL_RESERVE) ||
        xQueueReceive(tx_free_queue, &slot_index, 0) != pdTRUE) return false;

    ble_tx_slot_t *slot = &tx_slots[slot_index];
    slot->conn_handle = handle;
    slot->epoch = epoch;
    slot->control = control;
    // An empty record before every frame also repairs a subscribe-off/on
    // transition that abandoned a partly emitted record on this connection.
    slot->len = (uint16_t)(len + 1);
    slot->data[0] = 0;
    memcpy(slot->data + 1, data, len);
    QueueHandle_t queue = control ? tx_control_queue : tx_capture_queue;
    if (xQueueSend(queue, &slot_index, 0) != pdTRUE) {
        (void)xQueueSend(tx_free_queue, &slot_index, 0);
        return false;
    }
    if (tx_task_handle != NULL) xTaskNotifyGive(tx_task_handle);
    return true;
}

bool lp_ble_write(const uint8_t *data, size_t len, bool control)
{
    const uint32_t epoch = lp_ble_epoch();
    if (!lp_ble_session_ready(epoch)) return true;
    return write_for_epoch(data, len, control, epoch);
}

bool lp_ble_write_reply(const uint8_t *data, size_t len, uint32_t epoch)
{
    return write_for_epoch(data, len, true, epoch);
}

void lp_ble_get_stats(lp_ble_stats_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->bytes_total = atomic_load(&tx_bytes_total);
    out->notifications_total = atomic_load(&tx_notifications_total);
    out->notify_failures_total = atomic_load(&tx_notify_failures_total);
    out->capture_packets_total = atomic_load(&tx_capture_packets_total);
    out->queue_capacity = LP_BLE_TX_QUEUE_DEPTH;
    if (tx_free_queue != NULL) {
        const UBaseType_t free_slots = uxQueueMessagesWaiting(tx_free_queue);
        out->queue_depth = free_slots <= LP_BLE_TX_QUEUE_DEPTH
            ? LP_BLE_TX_QUEUE_DEPTH - (uint32_t)free_slots : 0;
    }
    const uint16_t handle = conn_handle;
    if (handle != LP_BLE_INVALID_CONN_HANDLE) out->flags |= LP_BLE_STATS_CONNECTED;
    if (notify_enabled) out->flags |= LP_BLE_STATS_NOTIFY_ENABLED;
    if (link_secured) out->flags |= LP_BLE_STATS_SECURED;
    out->mtu = atomic_load(&current_mtu);
    out->conn_interval = atomic_load(&current_conn_interval);
    out->conn_latency = atomic_load(&current_conn_latency);
    out->supervision_timeout = atomic_load(&current_supervision_timeout);
    out->tx_phy = atomic_load(&current_tx_phy);
    out->rx_phy = atomic_load(&current_rx_phy);
}
