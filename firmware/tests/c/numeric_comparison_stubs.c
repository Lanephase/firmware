#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>

#define BLE_SM_IOACT_NUMCMP 4
#define LP_BLE_INVALID_CONN_HANDLE UINT16_MAX
struct ble_npl_event { int unused; };
struct ble_sm_io { int action, numcmp_accept; };
typedef uint32_t ble_npl_time_t;
static uint32_t pending_comparison, enrollment_timer;
static _Atomic uint32_t comparison_reply;
static uint16_t enrollment_conn_handle = 7, conn_handle = 7;
static bool comparison_approved, expired, cancelled;
static int64_t now, enrollment_deadline_us = 30000;
static int calls, result, published;
static bool enrollment_pending(void) { return pending_comparison != 0; }
static int64_t esp_timer_get_time(void) { return now; }
static void cancel_enrollment(bool timeout) {
    expired = timeout;
    cancelled = true;
    comparison_approved = false;
    pending_comparison = 0;
}
static uint32_t ble_npl_time_ms_to_ticks32(uint32_t ms) { return ms / 10; }
static void ble_npl_callout_reset(uint32_t *timer, uint32_t ticks) { *timer = ticks; }
static int ble_sm_inject_io(uint16_t handle, struct ble_sm_io *input) {
    assert(handle == 7 && input->action == BLE_SM_IOACT_NUMCMP);
    calls++;
    result = input->numcmp_accept;
    return 0;
}
static void publish_pairing(void) { published++; }
