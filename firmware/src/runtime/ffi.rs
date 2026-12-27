//! The C boundary: functions the IDF platform provides, and the layout of the
//! one struct shared by value. See main/platform.h.
use core::sync::atomic::AtomicU32;

unsafe extern "C" {
    #[cfg(target_os = "none")]
    pub(super) fn lp_usb_suffix(out: *mut u8) -> bool;
    #[cfg(target_os = "none")]
    pub(super) fn lp_access_usb(request: *const u8, reply: *mut u8);
    #[cfg(target_os = "none")]
    pub(super) fn lp_logger_usb_read(request: *const u8);
    pub(super) fn lp_platform_fault(words: *mut u32) -> bool;
    pub(super) fn lp_platform_start() -> i32;
    pub(super) fn lp_platform_wait();
    pub(super) fn lp_platform_wake();
    pub(super) fn lp_platform_input_consumed();
    pub(super) fn lp_platform_emit(
        data: *const u8,
        len: usize,
        control: bool,
        usb_only: bool,
    ) -> u32;
    pub(super) fn lp_platform_stats(out: *mut PlatformStats);
    pub(super) fn esp_timer_get_time() -> i64;
    pub(super) fn lp_update_pending() -> bool;
    pub(super) fn lp_platform_tx(
        data: *const u8,
        len: usize,
        system_sequence: bool,
        report: bool,
        usb: bool,
        epoch: u32,
        expires_us: i64,
    );
    pub(super) fn lp_platform_enroll();
    pub(super) fn lp_lab_credentials(
        epoch: u32,
        op: u8,
        data: *const u8,
        length: usize,
        out: *mut u8,
    ) -> u8;
    pub(super) fn lp_license(
        usb: bool,
        epoch: u32,
        op: u8,
        data: *const u8,
        length: usize,
        out: *mut u8,
    ) -> u8;
    pub(super) fn lp_license_provisioned() -> bool;
    pub(super) fn lp_platform_slot() -> u32;
    pub(super) fn lp_ble_credential_ready(epoch: u32) -> bool;
    pub(super) fn lp_platform_display() -> bool;
    pub(super) fn lp_platform_identity(version: *mut u8) -> u8;
    pub(super) fn lp_platform_update(
        usb: bool,
        epoch: u32,
        operation: u8,
        value: u32,
        data: *const u8,
        length: usize,
    ) -> i32;
    pub(super) fn lp_platform_ble_reply(data: *const u8, len: usize, epoch: u32) -> bool;
    pub(super) fn lp_platform_update_expire();
    pub(super) fn lp_platform_ui_packets(pps: u32);
    pub(super) fn lp_platform_led();
    pub(super) fn lp_platform_enter() -> u32;
    pub(super) fn lp_platform_exit(state: u32);
}

/// Mirror of `lp_platform_stats_t`. Both sides assert the same size.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(super) struct PlatformStats {
    pub(super) uptime_ms: u32,
    pub(super) usb_bytes_total: u32,
    pub(super) ble_bytes_total: u32,
    pub(super) ble_notifications_total: u32,
    pub(super) usb_partial_drops_total: u32,
    pub(super) ble_notify_failures_total: u32,
    pub(super) usb_capture_packets_total: u32,
    pub(super) ble_capture_packets_total: u32,
    pub(super) flags: u32,
    pub(super) usb_queue_depth: u32,
    pub(super) usb_queue_capacity: u32,
    pub(super) ble_queue_depth: u32,
    pub(super) ble_queue_capacity: u32,
    pub(super) ble_mtu: u32,
    pub(super) ble_conn_interval: u32,
    pub(super) ble_conn_latency: u32,
    pub(super) ble_supervision_timeout: u32,
    pub(super) ble_tx_phy: u32,
    pub(super) ble_rx_phy: u32,
}
const _: () = assert!(core::mem::size_of::<PlatformStats>() == 19 * 4);

struct CriticalSection;
critical_section::set_impl!(CriticalSection);
unsafe impl critical_section::Impl for CriticalSection {
    unsafe fn acquire() -> u32 {
        unsafe { lp_platform_enter() }
    }
    unsafe fn release(state: u32) {
        unsafe { lp_platform_exit(state) }
    }
}

// All wake sources run in IDF task context. The USB interrupt wakes its blocking
// reader through the driver; it does not call Rust. See main/platform.c.
#[export_name = "__pender"]
fn pender(_: *mut ()) {
    unsafe { lp_platform_wake() }
}

// Symbols intentionally retained for debugger inspection without contaminating
// the CTG1 byte stream with logs.
#[no_mangle]
pub static LP_WIFI_RX_PACKETS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_CAPTURE_PACKETS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_RX_NO_BUFFER: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_RX_TOO_LARGE: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_BLE_INPUT_DROPS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_OUTPUT_DROPS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_USB_OUTPUT_DROPS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_BLE_OUTPUT_DROPS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_USB_CAPTURE_DROPS: AtomicU32 = AtomicU32::new(0);
#[no_mangle]
pub static LP_BLE_CAPTURE_DROPS: AtomicU32 = AtomicU32::new(0);
