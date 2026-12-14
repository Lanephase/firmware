// Poll the actual Embassy futures with memory-only ESP-IDF adapters. All
// shared channel and signal operations in this fixture run on one test thread.
use super::*;
use std::future::Future;
use std::pin::pin;
use std::task::{Context, Waker};

pub(super) static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
static PPS: AtomicU32 = AtomicU32::new(0);

#[export_name = "cits_platform_enter"]
extern "C" fn enter() -> u32 {
    0
}
#[export_name = "cits_platform_exit"]
extern "C" fn exit(_: u32) {}
#[export_name = "cits_platform_led"]
extern "C" fn led() {}
#[export_name = "cits_platform_update_expire"]
extern "C" fn expire() {}
#[export_name = "cits_platform_stats"]
unsafe extern "C" fn stats(out: *mut PlatformStats) {
    unsafe {
        (*out).uptime_ms = 1000;
        (*out).ble_mtu = 517;
    }
}
#[export_name = "cits_platform_ui_packets"]
extern "C" fn packets(count: u32) {
    PPS.store(count, Ordering::Relaxed);
}
#[export_name = "esp_timer_get_time"]
extern "C" fn time() -> i64 {
    100
}
#[export_name = "cits_platform_input_consumed"]
extern "C" fn consumed() {}
#[export_name = "cits_update_pending"]
extern "C" fn pending() -> bool {
    false
}
#[export_name = "cits_platform_slot"]
extern "C" fn slot() -> u32 {
    wire::ctg1::SLOT_16
}
#[export_name = "cits_ble_credential_ready"]
extern "C" fn credential_ready(epoch: u32) -> bool {
    epoch == 42
}
#[export_name = "cits_platform_display"]
extern "C" fn display() -> bool {
    true
}
#[export_name = "cits_platform_identity"]
extern "C" fn identity(_: *mut u8) -> u8 {
    0
}
#[export_name = "cits_platform_enroll"]
extern "C" fn enroll() {
    cits_rs_enroll_done(0);
}
#[export_name = "cits_lab_credentials"]
extern "C" fn credentials(_: u32, _: u8, _: *const u8, _: usize, _: *mut u8) -> u8 {
    8
}
#[export_name = "cits_platform_update"]
extern "C" fn update(_: bool, _: u32, _: u8, _: u32, _: *const u8, _: usize) -> i32 {
    wire::NOT_SUPPORTED
}

fn record(body: &[u8]) -> Vec<u8> {
    let mut raw = body.to_vec();
    raw.extend(wire::crc32(&raw).to_le_bytes());
    let mut frame = Vec::new();
    for part in raw.split(|b| *b == 0) {
        frame.push((part.len() + 1) as u8);
        frame.extend(part);
    }
    frame.push(0);
    frame
}

#[test]
fn capture_backpressure_statistics_and_link_reset() {
    let _guard = SERIAL.lock().unwrap();
    let mut cx = Context::from_waker(Waker::noop());
    let mut capture = pin!(__captures_task());
    let mut statistics = pin!(__statistics_task());
    let mut ble = pin!(__input_task(false));
    let mut usb = pin!(__input_task(true));
    let bytes = [255; MAX_PACKET + 1];
    // All pointer arguments below are either null (rejected) or refer to a
    // slice whose length is checked before passing it across the C ABI.
    unsafe {
        cits_rs_capture(core::ptr::null(), 0, 1, -65, 0, 0);
        cits_rs_capture(bytes.as_ptr(), 10, 1, -65, 3, 0);
        cits_rs_capture(bytes.as_ptr(), 10, 1, -65, 0, 1);
        cits_rs_capture(bytes.as_ptr(), bytes.len(), 1, -65, 0, 0);
        assert!(!cits_rs_input(core::ptr::null(), 0, true, 0));
        assert!(!cits_rs_input(bytes.as_ptr(), bytes.len(), false, 42));
    }
    assert_eq!(CITS_RX_TOO_LARGE.load(Ordering::Relaxed), 1);
    assert_eq!(CITS_WIFI_RX_PACKETS.load(Ordering::Relaxed), 0);
    for _ in 0..=config::RX_POOL {
        unsafe {
            cits_rs_capture(bytes.as_ptr(), 10, 1, -65, 0, 0);
        }
    }
    assert_eq!(CITS_RX_NO_BUFFER.load(Ordering::Relaxed), 1);
    assert_eq!(
        CITS_CAPTURE_PACKETS.load(Ordering::Relaxed),
        config::RX_POOL as u32
    );
    for _ in 0..=config::RX_POOL {
        assert!(capture.as_mut().poll(&mut cx).is_pending());
    }
    assert!(!RX_POOL.has_leases());
    cits_rs_statistics_tick();
    assert!(statistics.as_mut().poll(&mut cx).is_pending());
    assert_eq!(PPS.load(Ordering::Relaxed), config::RX_POOL as u32);
    assert_eq!(rate_per_second(1, u32::MAX, 1000), 2);
    assert_eq!(rate_per_second(u32::MAX, 0, 0), u32::MAX);

    let input = |part: &[u8], usb, session| unsafe {
        cits_rs_input(part.as_ptr(), part.len(), usb, session)
    };
    let frame = record(b"CTG1\x01\x09\x0c\x00\x78\x56\x34\x12");
    let start = routing_tests::BLE_CALLS.load(Ordering::Relaxed);
    assert!(input(&frame[..5], false, 42));
    cits_rs_ble_gap();
    assert!(input(&frame[5..], false, 42));
    assert!(input(&frame[..5], false, 41));
    assert!(input(&frame[5..], false, 42));
    assert!(!input(&frame, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing_tests::BLE_CALLS.load(Ordering::Relaxed), start);
    assert!(input(&frame, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing_tests::BLE_CALLS.load(Ordering::Relaxed), start + 1);
    let start = routing_tests::USB_CALLS.load(Ordering::Relaxed);
    assert!(input(&frame, true, 0));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing_tests::USB_CALLS.load(Ordering::Relaxed), start + 1);
    let mut requests = record(b"CTG1\x01\x0d\x0c\x00\x78\x56\x34\x12");
    requests.extend(record(b"CTG1\x01\x04\x0c\0\x01\0\0\0"));
    requests.extend(record(b"CTG1\x01\x07\x14\0\x01\0\0\0\x04\0\0\0\0\0\0\0"));
    let info = record(b"CTG1\x01\x0b\x10\0\x01\0\0\0\0\x01\0\0");
    requests.extend(&info); // BLE-only command must be ignored on USB.
    assert!(input(&requests, true, 0));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing_tests::USB_CALLS.load(Ordering::Relaxed), start + 4);
    let replies = routing_tests::BLE_CALLS.load(Ordering::Relaxed);
    assert!(input(&info, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(
        routing_tests::BLE_CALLS.load(Ordering::Relaxed),
        replies + 1
    );
    assert!(!USB_INPUT.has_leases() && !BLE_INPUT.has_leases());
}
