#include "lp_access.h"
#include "lp_ble_internal.h"
#include "sdkconfig.h"
#include "ui/ui.h"
#include "settings.h"
#include "lp_logger.h"

#include <stdbool.h>
#include <string.h>
#include <stdatomic.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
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
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define LP_BLE_DEVICE_NAME "Lanephase"
#define LP_BLE_ENROLLMENT_WINDOW_US (30LL * 1000LL * 1000LL)

enum enrollment_mode {
    ENROLLMENT_CLOSED,
    ENROLLMENT_ON_STARTUP,
    ENROLLMENT_ON_TOUCH,
    ENROLLMENT_OVER_USB,
};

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
#if CONFIG_LP_FEATURE_STATUS_LIGHT
static const ble_uuid128_t settings_extension_uuid = BLE_UUID128_INIT(
    0x7d, 0x4f, 0x5c, 0x80, 0x6f, 0x4e, 0x19, 0xb5,
    0xf3, 0x4e, 0x7f, 0xf9, 0x03, 0x00, 0x50, 0x4c);
static uint8_t settings_extension;
#endif

static lp_ble_rx_callback_t rx_callback;
static uint16_t tx_value_handle;
static _Atomic uint16_t conn_handle = LP_BLE_INVALID_CONN_HANDLE;
static _Atomic bool notify_enabled;
static _Atomic bool link_secured;
static _Atomic bool owner_authenticated;
static enum enrollment_mode enrollment_mode;
static bool startup_enrollment_checked;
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
static bool display_passkey, local_enrollment, pairing_failed, pairing_expired;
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

static bool enrollment_pending(void)
{
    return enrollment_mode != ENROLLMENT_CLOSED ||
           enrollment_conn_handle != LP_BLE_INVALID_CONN_HANDLE;
}

/* Source of truth stays on the NimBLE host; the UI receives a copy. */
static void publish_pairing(void)
{
    lp_ui_pairing_t ui = {
        .local_pairing = local_enrollment,
        .deadline_ms = (uint32_t)(enrollment_deadline_us / 1000),
        .numeric = local_enrollment,
        .comparison_token = pending_comparison,
        .passkey = enrollment_passkey,
    };
    if (!lp_ble_owner_store_ready()) ui.link = LP_LINK_ERROR;
    else if (link_secured) ui.link = LP_LINK_CONNECTED;
    else if (enrollment_pending()) {
        ui.code_visible = display_passkey && !comparison_approved;
        ui.link = !ui.code_visible && conn_handle == LP_BLE_INVALID_CONN_HANDLE ?
                  LP_LINK_USB_OPEN : LP_LINK_PAIRING;
    } else if (conn_handle != LP_BLE_INVALID_CONN_HANDLE) ui.link = LP_LINK_SECURING;
    else if (lp_ble_owner_valid()) ui.link = LP_LINK_WAITING;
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
    if (!local_enrollment || !lp_ble_owner_store_ready() || lp_ble_owner_valid() ||
        enrollment_pending() || conn_handle != LP_BLE_INVALID_CONN_HANDLE) return;
    /* Never delete a prior bond or disconnect an existing owner through touch. */
    if (lp_ble_bond_count() != 0) return;
    arm_enrollment(ENROLLMENT_ON_TOUCH);
}

static void on_touch_cancel(struct ble_npl_event *event)
{
    (void)event;
    if (local_enrollment && enrollment_pending() && !comparison_approved) {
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
    if (mode != ENROLLMENT_CLOSED && esp_timer_get_time() >= enrollment_deadline_us) {
        cancel_enrollment(true);
        return ENROLLMENT_CLOSED;
    }
    enrollment_mode = ENROLLMENT_CLOSED;
    return mode;
}

static int settings_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr;
    if (!lp_access_ble_allowed(lp_ble_epoch())) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
    const bool extended = arg != NULL;
    if (conn != conn_handle || !link_secured || !lp_ble_owner_valid() || !notify_enabled)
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

static const ble_uuid128_t logger_uuid = BLE_UUID128_INIT(
    0x7d, 0x4f, 0x5c, 0x80, 0x6f, 0x4e, 0x19, 0xb5,
    0xf3, 0x4e, 0x7f, 0xf9, 0x04, 0x00, 0x50, 0x4c);

static int logger_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr;
    (void)arg;
    uint32_t epoch = lp_ble_epoch();
    if (conn != conn_handle || !lp_ble_session_ready(epoch) || !lp_ble_owner_valid())
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint8_t bytes[LP_LOG_REPLY_MAX];
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        size_t length = lp_logger_reply(epoch, bytes);
        return length && !os_mbuf_append(ctx->om, bytes, length) ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    uint16_t n = 0;
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || OS_MBUF_PKTLEN(ctx->om) > 20 ||
        ble_hs_mbuf_to_flat(ctx->om, bytes, 20, &n))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    return lp_logger_request(epoch, bytes, n) ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static const ble_uuid128_t access_uuid = BLE_UUID128_INIT(
    0x7d, 0x4f, 0x5c, 0x80, 0x6f, 0x4e, 0x19, 0xb5,
    0xf3, 0x4e, 0x7f, 0xf9, 0x05, 0x00, 0x50, 0x4c);
static int access_control(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr;
    (void)arg;
    uint32_t epoch = lp_ble_epoch();
    if (conn != conn_handle || !lp_ble_session_ready(epoch) || !lp_ble_owner_valid())
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint8_t bytes[8];
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        lp_access_ble_status(epoch, bytes);
        return os_mbuf_append(ctx->om, bytes, 4) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint16_t size = 0;
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || OS_MBUF_PKTLEN(ctx->om) != 8 ||
        ble_hs_mbuf_to_flat(ctx->om, bytes, 8, &size)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    return lp_access_ble(epoch, bytes, size) ? 0 : BLE_ATT_ERR_UNLIKELY;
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
                .uuid = &logger_uuid.u,
                .access_cb = logger_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
            {
                .uuid = &settings_uuid.u,
                .access_cb = settings_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
#if CONFIG_LP_FEATURE_STATUS_LIGHT
            {
                .uuid = &settings_extension_uuid.u,
                .access_cb = settings_access,
                .arg = &settings_extension,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
#endif
            {
                .uuid = &access_uuid.u,
                .access_cb = access_control,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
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
    lp_ble_tx_wake();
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
        /* USB authorizes one attempt. Request SMP from the peripheral as well:
         * CoreBluetooth does not expose a central-side pair() operation. */
        const bool start_pairing = mode != ENROLLMENT_CLOSED;
        ble_hs_cfg.sm_mitm = display_passkey && start_pairing;
        if (start_pairing ||
            (lp_ble_owner_is(&desc.peer_id_addr) && lp_ble_peer_bonded(&desc.peer_id_addr))) {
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
                !lp_ble_peer_bonded(&desc.peer_id_addr) ||
                lp_ble_owner_save(&desc.peer_id_addr) != ESP_OK) {
                (void)ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }
            (void)lp_ble_owner_prune();
        }
        enrollment_conn_handle = LP_BLE_INVALID_CONN_HANDLE;
        if (!lp_ble_owner_is(&desc.peer_id_addr)) {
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
        lp_ble_tx_wake();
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
        lp_ble_owner_open();
#if CONFIG_LP_AUTO_PAIR_UNOWNED
        /* A host resync must not reopen the window. A store error must not be
         * treated as an empty store. */
        if (lp_ble_owner_store_ready() && !lp_ble_owner_valid() &&
            enrollment_mode == ENROLLMENT_CLOSED && lp_ble_bond_count() == 0) {
            // Touch devices start their full window after language selection.
            if (!lp_ui_needs_language()) arm_enrollment(ENROLLMENT_ON_STARTUP);
        }
#endif
    }
    atomic_store(&host_ready, advertise() && lp_ble_owner_store_ready());
    publish_pairing();
}

bool lp_ble_host_ready(void) { return atomic_load(&host_ready); }

uint16_t lp_ble_conn_handle(void) { return atomic_load(&conn_handle); }

uint16_t lp_ble_tx_value_handle(void) { return tx_value_handle; }

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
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
    if (!lp_ble_tx_init()) return ESP_ERR_NO_MEM;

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
    if (!lp_ble_tx_start()) return ESP_ERR_NO_MEM;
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
    if (!lp_access_usb_enroll() || !lp_ble_owner_store_ready() || lp_ble_owner_prune() != 0) {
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

void lp_ble_get_stats(lp_ble_stats_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    lp_ble_tx_stats(out);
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
