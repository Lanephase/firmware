// Poll the actual Embassy futures with memory-only ESP-IDF adapters. All
// shared channel and signal operations in this fixture run on one test thread.
use super::*;
use std::future::Future;
use std::pin::pin;
use std::task::{Context, Waker};

pub(super) static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
static PPS: AtomicU32 = AtomicU32::new(0);

#[export_name = "lp_platform_enter"]
extern "C" fn enter() -> u32 {
    0
}
#[export_name = "lp_platform_exit"]
extern "C" fn exit(_: u32) {}
#[export_name = "lp_platform_led"]
extern "C" fn led() {}
#[export_name = "lp_platform_update_expire"]
extern "C" fn expire() {}
#[export_name = "lp_platform_stats"]
unsafe extern "C" fn stats(out: *mut PlatformStats) {
    unsafe {
        (*out).uptime_ms = 1000;
        (*out).ble_mtu = 517;
    }
}
#[export_name = "lp_platform_ui_packets"]
extern "C" fn packets(count: u32) {
    PPS.store(count, Ordering::Relaxed);
}
#[export_name = "esp_timer_get_time"]
extern "C" fn time() -> i64 {
    100
}
#[export_name = "lp_platform_input_consumed"]
extern "C" fn consumed() {}
#[export_name = "lp_update_pending"]
extern "C" fn pending() -> bool {
    false
}
#[export_name = "lp_platform_slot"]
extern "C" fn slot() -> u32 {
    wire::ctg1::SLOT_16
}
#[export_name = "lp_ble_credential_ready"]
extern "C" fn credential_ready(epoch: u32) -> bool {
    epoch == 42
}
#[export_name = "lp_platform_display"]
extern "C" fn display() -> bool {
    true
}
#[export_name = "lp_platform_identity"]
extern "C" fn identity(_: *mut u8) -> u8 {
    0
}
#[export_name = "lp_platform_enroll"]
extern "C" fn enroll() {
    lp_rs_enroll_done(0);
}
#[export_name = "lp_lab_credentials"]
extern "C" fn credentials(_: u32, _: u8, _: *const u8, _: usize, _: *mut u8) -> u8 {
    8
}
#[export_name = "lp_platform_update"]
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

fn its_frame(port: u16, message_id: u8, version: u8, basic_header: u8) -> Vec<u8> {
    const MAC_HEADER: usize = 24;
    const LLC_LEN: usize = 8;
    const GN_BASIC_LEN: usize = 4;
    const GN_COMMON_LEN: usize = 8;
    const GN_EXTENSION_LEN: usize = 28;
    const BTP_LEN: usize = 11;

    let basic = MAC_HEADER + LLC_LEN;
    let common = basic + GN_BASIC_LEN;
    let btp = common + GN_COMMON_LEN + GN_EXTENSION_LEN;
    let mut frame = vec![0; btp + BTP_LEN];
    frame[0] = 0x08; // Data frame, no QoS.
    frame[4..10].fill(0xff); // Broadcast destination for configured host tests.
    frame[MAC_HEADER..MAC_HEADER + LLC_LEN]
        .copy_from_slice(&[0xaa, 0xaa, 0x03, 0, 0, 0, 0x89, 0x47]);
    frame[basic] = basic_header;
    frame[common] = 0x10; // GeoNetworking protocol version 1.
    frame[common + 1] = 0x50; // GeoBroadcast header, 28-byte extension.
    frame[common + 4..common + 6].copy_from_slice(&(BTP_LEN as u16).to_be_bytes());
    frame[btp..btp + 2].copy_from_slice(&port.to_be_bytes());
    let its = btp + 4;
    frame[its] = version;
    frame[its + 1] = message_id;
    frame
}

#[test]
fn capture_backpressure_statistics_and_link_reset() {
    let _guard = SERIAL.lock().unwrap();
    // Other capture tests share these process-wide firmware counters.
    for counter in [
        &LP_WIFI_RX_PACKETS,
        &LP_CAPTURE_PACKETS,
        &LP_RX_NO_BUFFER,
        &LP_RX_TOO_LARGE,
    ] {
        counter.store(0, Ordering::Relaxed);
    }
    let mut cx = Context::from_waker(Waker::noop());
    let mut capture = pin!(__captures_task());
    let mut statistics = pin!(__statistics_task());
    let mut ble = pin!(__input_task(false));
    let mut usb = pin!(__input_task(true));
    let bytes = [255; MAX_PACKET + 1];
    // All pointer arguments below are either null (rejected) or refer to a
    // slice whose length is checked before passing it across the C ABI.
    unsafe {
        lp_rs_capture(core::ptr::null(), 0, 1, -65, 0, 0);
        lp_rs_capture(bytes.as_ptr(), 10, 1, -65, 3, 0);
        lp_rs_capture(bytes.as_ptr(), 10, 1, -65, 0, 1);
        lp_rs_capture(bytes.as_ptr(), bytes.len(), 1, -65, 0, 0);
        assert!(!lp_rs_input(core::ptr::null(), 0, true, 0));
        assert!(!lp_rs_input(bytes.as_ptr(), bytes.len(), false, 42));
    }
    assert_eq!(LP_RX_TOO_LARGE.load(Ordering::Relaxed), 1);
    assert_eq!(LP_WIFI_RX_PACKETS.load(Ordering::Relaxed), 0);
    for _ in 0..=config::RX_POOL {
        unsafe {
            lp_rs_capture(bytes.as_ptr(), 10, 1, -65, 0, 0);
        }
    }
    assert_eq!(LP_RX_NO_BUFFER.load(Ordering::Relaxed), 1);
    assert_eq!(
        LP_CAPTURE_PACKETS.load(Ordering::Relaxed),
        config::RX_POOL as u32
    );
    for _ in 0..=config::RX_POOL {
        assert!(capture.as_mut().poll(&mut cx).is_pending());
    }
    assert!(!RX_POOL.has_leases());
    lp_rs_statistics_tick();
    assert!(statistics.as_mut().poll(&mut cx).is_pending());
    assert_eq!(PPS.load(Ordering::Relaxed), config::RX_POOL as u32);
    assert_eq!(rate_per_second(1, u32::MAX, 1000), 2);
    assert_eq!(rate_per_second(u32::MAX, 0, 0), u32::MAX);

    let input =
        |part: &[u8], usb, session| unsafe { lp_rs_input(part.as_ptr(), part.len(), usb, session) };
    let frame = record(b"CTG1\x01\x09\x0c\x00\x78\x56\x34\x12");
    let start = routing_tests::BLE_CALLS.load(Ordering::Relaxed);
    assert!(input(&frame[..5], false, 42));
    lp_rs_ble_gap();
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

#[test]
fn signed_receive_statistics_require_bounded_inline_payloads() {
    use message_family::{classify, MessageFamily};
    let frame = its_frame(2003, 5, 2, 0x12);
    let mut wrapped = frame[..36].to_vec();
    wrapped.extend_from_slice(&[3, 129, 0, 64, 3, 128, 47]);
    wrapped.extend_from_slice(&frame[36..]);
    wrapped.push(0); // No signature verdict is implied by a family counter.
    assert_eq!(classify(&wrapped), MessageFamily::Mapem);
    for end in 0..wrapped.len() {
        assert_eq!(classify(&wrapped[..end]), MessageFamily::Other);
    }
    for bad in [0, 46, 48, 128, 129, 130, 255] {
        wrapped[42] = bad;
        assert_eq!(classify(&wrapped), MessageFamily::Other);
    }
}

#[test]
fn message_family_counts_cover_accepted_captures_only() {
    let _guard = SERIAL.lock().unwrap();
    for counter in &MESSAGE_FAMILY_COUNTS {
        counter.store(0, Ordering::Relaxed);
    }

    let mut cx = Context::from_waker(Waker::noop());
    let mut capture = pin!(__captures_task());
    let families = [
        (2001, 2), // CAM
        (2002, 1), // DENM
        (2003, 5), // MAPEM
        (2004, 4), // SPATEM
        (2006, 6), // IVIM
    ];
    for (port, message_id) in families {
        let frame = its_frame(port, message_id, 1, 0x11);
        unsafe { lp_rs_capture(frame.as_ptr(), frame.len(), 1, -65, 0, 0) };
        assert!(capture.as_mut().poll(&mut cx).is_pending());
    }

    let mut other = [
        its_frame(2001, 2, 1, 0x12), // Signed packet.
        its_frame(2999, 2, 1, 0x11), // Unknown BTP service.
        its_frame(2001, 2, 3, 0x11), // Unsupported ITS protocol version.
    ];
    let mut incomplete = its_frame(2004, 4, 1, 0x11);
    incomplete.pop();
    other[0..2].iter_mut().for_each(|frame| {
        unsafe { lp_rs_capture(frame.as_ptr(), frame.len(), 1, -65, 0, 0) };
        assert!(capture.as_mut().poll(&mut cx).is_pending());
    });
    unsafe { lp_rs_capture(other[2].as_ptr(), other[2].len(), 1, -65, 0, 0) };
    assert!(capture.as_mut().poll(&mut cx).is_pending());
    unsafe { lp_rs_capture(incomplete.as_ptr(), incomplete.len(), 1, -65, 0, 0) };
    assert!(capture.as_mut().poll(&mut cx).is_pending());

    // Fill the bounded receive pool, then verify the next otherwise valid
    // message is not counted because it was not accepted into the capture queue.
    let unknown = its_frame(2999, 2, 1, 0x11);
    for _ in 0..config::RX_POOL {
        unsafe { lp_rs_capture(unknown.as_ptr(), unknown.len(), 1, -65, 0, 0) };
    }
    let cam = its_frame(2001, 2, 1, 0x11);
    unsafe { lp_rs_capture(cam.as_ptr(), cam.len(), 1, -65, 0, 0) };

    let mut counts = [u32::MAX; message_family::COUNT];
    unsafe { lp_settings_counts(counts.as_mut_ptr()) };
    assert_eq!(counts, [1, 1, 1, 1, 1, 4 + config::RX_POOL as u32]);
    unsafe { lp_settings_counts(core::ptr::null_mut()) };

    for _ in 0..=config::RX_POOL {
        assert!(capture.as_mut().poll(&mut cx).is_pending());
    }
    assert!(!RX_POOL.has_leases());
}

#[test]
fn unicast_capture_obeys_selected_profile() {
    let _guard = SERIAL.lock().unwrap();
    let mut frame = its_frame(2001, 2, 2, 0x11);
    frame[4..10].copy_from_slice(&[2, 0, 0, 0, 0, 1]);
    let before = LP_CAPTURE_PACKETS.load(Ordering::Relaxed);
    unsafe { lp_rs_capture(frame.as_ptr(), frame.len(), 1, -65, 0, 0) };
    assert_eq!(
        LP_CAPTURE_PACKETS.load(Ordering::Relaxed) - before,
        u32::from(!config::BROADCAST_ONLY)
    );
    let mut cx = Context::from_waker(Waker::noop());
    let mut captures = pin!(__captures_task());
    assert!(captures.as_mut().poll(&mut cx).is_pending());
    assert!(!RX_POOL.has_leases());
}

#[test]
fn dcc_diagnostics_query_replies_without_changing_gate_or_queueing_tx() {
    let _guard = SERIAL.lock().unwrap();
    if !config::LAB_DCC || config::RX_ONLY {
        return;
    }

    let mut request = b"CTG1\x01\x0f\x10\x00".to_vec();
    request.extend(42u32.to_le_bytes());
    request.extend(wire::ctg1::DCC_MAJOR.to_le_bytes());
    request.extend(wire::ctg1::DCC_MINOR.to_le_bytes());
    let request = record(&request);
    let before_gate = DCC_STATE.lock(|state| state.borrow().snapshot());
    let before_snapshot = dcc_telemetry::snapshot(100);
    let replies = routing_tests::USB_CALLS.load(Ordering::Relaxed);
    let mut cx = Context::from_waker(Waker::noop());
    let mut input = pin!(__input_task(true));

    assert!(unsafe { lp_rs_input(request.as_ptr(), request.len(), true, 0) });
    assert!(input.as_mut().poll(&mut cx).is_pending());

    assert_eq!(
        routing_tests::USB_CALLS.load(Ordering::Relaxed),
        replies + 1
    );
    assert_eq!(
        DCC_STATE.lock(|state| state.borrow().snapshot()),
        before_gate
    );
    assert_eq!(dcc_telemetry::snapshot(100), before_snapshot);
    assert!(!TX_POOL.has_leases());
    assert!(!USB_INPUT.has_leases());
}
