// Poll the actual Embassy futures with memory-only ESP-IDF adapters. All
// shared channel and signal operations in this fixture run on one test thread.
use super::*;
use std::future::Future;
use std::pin::pin;
use std::sync::atomic::AtomicI64;
use std::task::{Context, Waker};

static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
use routing::REPLIES;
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
#[export_name = "lp_platform_fault"]
extern "C" fn fault(_: *mut u32) -> bool {
    false
}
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
/// Firmware clock in microseconds. Tests that move it restore `DEFAULT_NOW`.
const DEFAULT_NOW: i64 = 100;
static NOW: AtomicI64 = AtomicI64::new(DEFAULT_NOW);
#[export_name = "esp_timer_get_time"]
extern "C" fn time() -> i64 {
    NOW.load(Ordering::Relaxed)
}

/// One `lp_platform_tx` call as the IDF radio worker would receive it.
#[derive(Clone, Debug, PartialEq)]
struct RadioJob {
    bytes: Vec<u8>,
    usb: bool,
    epoch: u32,
    expires_us: i64,
}
static RADIO_JOBS: std::sync::Mutex<Vec<RadioJob>> = std::sync::Mutex::new(Vec::new());
#[export_name = "lp_platform_tx"]
unsafe extern "C" fn radio_tx(
    data: *const u8,
    len: usize,
    _system_sequence: bool,
    _report: bool,
    usb: bool,
    epoch: u32,
    expires_us: i64,
) {
    // SAFETY: the transmit task passes its leased packet, valid until TX_DONE.
    let bytes = unsafe { core::slice::from_raw_parts(data, len) }.to_vec();
    RADIO_JOBS.lock().unwrap().push(RadioJob {
        bytes,
        usb,
        epoch,
        expires_us,
    });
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
#[export_name = "lp_license"]
extern "C" fn license(_: bool, _: u32, _: u8, _: *const u8, _: usize, _: *mut u8) -> u8 {
    8
}
#[export_name = "lp_license_provisioned"]
extern "C" fn license_provisioned() -> bool {
    false
}
#[export_name = "lp_platform_update"]
extern "C" fn update(_: bool, _: u32, _: u8, _: u32, _: *const u8, _: usize) -> i32 {
    wire::NOT_SUPPORTED
}

/// CRC plus COBS for fixtures whose zero-free runs stay below 254 bytes.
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

/// A Lab TX frame of `len` bytes: data header, LLC/SNAP and a Basic Header
/// with the given next header and encoded lifetime, one hop.
fn lab_gn_frame(len: usize, basic: u8, encoded_lifetime: u8) -> Vec<u8> {
    use wire::frame::*;
    let mut packet = vec![0; len];
    packet[0] = DATA;
    packet[LAB_MAC_HEADER..LAB_GN_BASIC].copy_from_slice(&LLC_SNAP_ITS);
    packet[LAB_GN_BASIC..LAB_GN_BASIC + 4].copy_from_slice(&[basic, 0, encoded_lifetime, 1]);
    packet
}

fn its_frame(port: u16, message_id: u8, version: u8, basic_header: u8) -> Vec<u8> {
    use wire::frame::LAB_GN_BASIC;
    const GN_BASIC_LEN: usize = 4;
    const GN_COMMON_LEN: usize = 8;
    const GN_EXTENSION_LEN: usize = 28;
    const BTP_LEN: usize = 11;

    let common = LAB_GN_BASIC + GN_BASIC_LEN;
    let btp = common + GN_COMMON_LEN + GN_EXTENSION_LEN;
    let mut frame = lab_gn_frame(btp + BTP_LEN, basic_header, 0);
    frame[LAB_GN_BASIC + 3] = 0; // No hop limit in receive fixtures.
    frame[4..10].fill(0xff); // Broadcast destination for configured host tests.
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
    let mut capture = pin!(captures_future());
    let mut statistics = pin!(statistics_future());
    let mut ble = pin!(input_future(false));
    let mut usb = pin!(input_future(true));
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
    let start = routing::BLE_CALLS.load(Ordering::Relaxed);
    assert!(input(&frame[..5], false, 42));
    lp_rs_ble_gap();
    assert!(input(&frame[5..], false, 42));
    assert!(input(&frame[..5], false, 41));
    assert!(input(&frame[5..], false, 42));
    assert!(!input(&frame, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing::BLE_CALLS.load(Ordering::Relaxed), start);
    assert!(input(&frame, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing::BLE_CALLS.load(Ordering::Relaxed), start + 1);
    let start = routing::USB_CALLS.load(Ordering::Relaxed);
    assert!(input(&frame, true, 0));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing::USB_CALLS.load(Ordering::Relaxed), start + 1);
    let mut requests = record(b"CTG1\x01\x0d\x0c\x00\x78\x56\x34\x12");
    requests.extend(record(b"CTG1\x01\x04\x0c\0\x01\0\0\0"));
    requests.extend(record(b"CTG1\x01\x07\x14\0\x01\0\0\0\x04\0\0\0\0\0\0\0"));
    let info = record(b"CTG1\x01\x0b\x10\0\x01\0\0\0\0\x01\0\0");
    requests.extend(&info); // BLE-only command must be ignored on USB.
    assert!(input(&requests, true, 0));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing::USB_CALLS.load(Ordering::Relaxed), start + 4);
    let replies = routing::BLE_CALLS.load(Ordering::Relaxed);
    assert!(input(&info, false, 42));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert_eq!(routing::BLE_CALLS.load(Ordering::Relaxed), replies + 1);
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
    let mut capture = pin!(captures_future());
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
    let mut captures = pin!(captures_future());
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
    let replies = routing::USB_CALLS.load(Ordering::Relaxed);
    let mut cx = Context::from_waker(Waker::noop());
    let mut input = pin!(input_future(true));

    assert!(unsafe { lp_rs_input(request.as_ptr(), request.len(), true, 0) });
    assert!(input.as_mut().poll(&mut cx).is_pending());

    assert_eq!(routing::USB_CALLS.load(Ordering::Relaxed), replies + 1);
    assert_eq!(
        DCC_STATE.lock(|state| state.borrow().snapshot()),
        before_gate
    );
    assert_eq!(dcc_telemetry::snapshot(100), before_snapshot);
    assert!(!TX_POOL.has_leases());
    assert!(!USB_INPUT.has_leases());
}

fn submit_record(id: u32, packet: &[u8]) -> Vec<u8> {
    let mut raw = b"CTG1\x01\x02\x10\x00".to_vec();
    raw.extend(id.to_le_bytes());
    raw.extend((packet.len() as u16).to_le_bytes());
    raw.extend(0u16.to_le_bytes());
    raw.extend(packet);
    record(&raw)
}

fn discover_record(id: u32) -> Vec<u8> {
    let mut raw = b"CTG1\x01\x0d\x0c\x00".to_vec();
    raw.extend(id.to_le_bytes());
    record(&raw)
}

/// Decoded control replies as (USB, kind, request id, record).
fn take_replies() -> Vec<(bool, u8, u32, Vec<u8>)> {
    let mut decoded = Vec::new();
    for (usb, bytes) in REPLIES.lock().unwrap().drain(..) {
        let mut decoder = Decoder::new();
        let records: Vec<Vec<u8>> = bytes
            .iter()
            .filter_map(|&byte| decoder.push(byte).map(<[u8]>::to_vec))
            .collect();
        assert_eq!(records.len(), 1, "one CTG1 record per reply");
        let record = records.into_iter().next().unwrap();
        let id = u32::from_le_bytes(record[8..12].try_into().unwrap());
        decoded.push((usb, record[5], id, record));
    }
    decoded
}

fn result_status(record: &[u8]) -> i32 {
    assert_eq!(record[5], wire::ctg1::RESULT);
    i32::from_le_bytes(record[12..16].try_into().unwrap())
}

/// Writes a deterministic trace when LP_TEST_TRACE_DIR is set. Lines depend only on the
/// build configuration and the virtual firmware clock, never on wall time.
fn write_trace(name: &str, lines: &[String]) {
    let Some(directory) = std::env::var_os("LP_TEST_TRACE_DIR") else {
        return;
    };
    let header = format!(
        "{{\"test\":\"{name}\",\"lab_dcc\":{},\"rx_only\":{},\"tx_pool\":{},\"max_packet\":{}}}",
        config::LAB_DCC,
        config::RX_ONLY,
        config::TX_POOL,
        MAX_PACKET
    );
    let mut text = header + "\n";
    for line in lines {
        text.push_str(line);
        text.push('\n');
    }
    std::fs::create_dir_all(&directory).unwrap();
    std::fs::write(
        std::path::Path::new(&directory).join(format!("{name}.jsonl")),
        text,
    )
    .unwrap();
}

fn trace_line(t_us: i64, usb: bool, id: u32, status: i32) -> String {
    let transport = if usb { "usb" } else { "ble" };
    let wait = match status as u32 {
        code if code >> 16 == 0x0dcc => format!(",\"wait_ms\":{}", code & 0xffff),
        _ => String::new(),
    };
    format!(
        "{{\"t_us\":{t_us},\"transport\":\"{transport}\",\"id\":{id},\"status\":{status}{wait}}}"
    )
}

/// USB and BLE producers share the TX pool, the transmit task and the DCC gate.
/// Every reply must reach only its producer with the original request id. Deferral
/// codes must count down with elapsed firmware time, and pool exhaustion must reject
/// only the request that did not fit. Capability replies keep the receiver profile.
#[test]
fn shared_tx_load_from_usb_and_ble_correlates_ids_waits_and_pressure() {
    let _guard = SERIAL.lock().unwrap();
    const TRACE: &str = "shared-tx-load";
    if !config::LAB_DCC || config::RX_ONLY {
        write_trace(
            TRACE,
            &["{\"skipped\":\"no Lab DCC transmit path\"}".to_string()],
        );
        return;
    }
    const BLE: u32 = 42;
    let mut trace = Vec::new();
    const T0: i64 = 2_000_000;
    let packet = lab_gn_frame(100, wire::frame::GN_COMMON, 0x05); // SHB, one-second lifetime.

    NOW.store(T0, Ordering::Relaxed);
    DCC_STATE.lock(|state| *state.borrow_mut() = crate::dcc::Gate::new());
    REPLIES.lock().unwrap().clear();
    RADIO_JOBS.lock().unwrap().clear();
    let mut cx = Context::from_waker(Waker::noop());
    let mut usb = pin!(input_future(true));
    let mut ble = pin!(input_future(false));
    let mut transmit = pin!(transmit_future());
    let feed = |bytes: &[u8], from_usb: bool| unsafe {
        lp_rs_input(
            bytes.as_ptr(),
            bytes.len(),
            from_usb,
            if from_usb { 0 } else { BLE },
        )
    };

    // Profile before any load, from both producers.
    assert!(feed(&discover_record(900), true));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert!(feed(&discover_record(901), false));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    let idle = take_replies();
    assert_eq!(idle.len(), 2);

    // Fill the pool: USB takes all but one slot, BLE the last; one more BLE submit overflows.
    let usb_ids: Vec<u32> = (1..config::TX_POOL as u32).collect();
    for &id in &usb_ids {
        assert!(feed(&submit_record(id, &packet), true));
        assert!(usb.as_mut().poll(&mut cx).is_pending());
    }
    for id in [101, 102] {
        assert!(feed(&submit_record(id, &packet), false));
        assert!(ble.as_mut().poll(&mut cx).is_pending());
    }
    // The receiver reports busy on both transports while TX leases are held.
    assert!(feed(&discover_record(902), true));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert!(feed(&discover_record(903), false));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    let pressure = take_replies();
    assert_eq!(pressure.len(), 3);
    assert_eq!(&pressure[0].0, &false);
    assert_eq!(
        (pressure[0].2, result_status(&pressure[0].3)),
        (102, wire::NO_MEM)
    );
    trace.push(trace_line(0, false, 102, wire::NO_MEM));
    let busy = [&pressure[1], &pressure[2]];
    assert_eq!(
        (busy[0].0, busy[0].2, busy[1].0, busy[1].2),
        (true, 902, false, 903)
    );
    let field = |record: &[u8], offset: usize| {
        u32::from_le_bytes(record[offset..offset + 4].try_into().unwrap())
    };
    for (index, reply) in busy.iter().enumerate() {
        let before = &idle[index].3;
        assert_eq!(reply.1, wire::ctg1::CAPABILITIES);
        assert_eq!(
            reply.3[wire::ctg1::OFFSET_PROFILE],
            before[wire::ctg1::OFFSET_PROFILE]
        );
        assert_eq!(
            field(&reply.3, wire::ctg1::OFFSET_COMPILED),
            field(before, wire::ctg1::OFFSET_COMPILED)
        );
        assert_ne!(
            field(before, wire::ctg1::OFFSET_ALLOWED) & wire::ctg1::FEATURE_LAB,
            0
        );
        assert_eq!(
            field(&reply.3, wire::ctg1::OFFSET_ALLOWED) & wire::ctg1::FEATURE_LAB,
            0
        );
    }

    // Radio worker: the same order as lp_tx_handoff, with the real DCC gate.
    let mut expected = std::collections::BTreeMap::new();
    let mut waits = Vec::new();
    let mut driver_calls = 0;
    let mut open_us: Option<i64> = None;
    let mut work = |now: i64, job: RadioJob| -> i32 {
        assert_eq!(
            job.expires_us,
            T0 + 1_000_000,
            "residence starts at the first byte"
        );
        let status = if now >= job.expires_us {
            wire::TIMEOUT
        } else {
            lp_rs_dcc_gate(job.bytes.len() as u32, now) as i32
        };
        // Independent expectation from the gate opening seen after the previous admission.
        let model = match open_us {
            _ if now >= job.expires_us => wire::TIMEOUT,
            Some(open) if now < open => {
                let wait = ((open - now + 999) / 1_000).clamp(1, 1_000) as i32;
                waits.push(wait);
                0x0dcc_0000 | wait
            }
            _ => wire::OK,
        };
        assert_eq!(status, model);
        if status == wire::OK {
            driver_calls += 1;
            open_us = DCC_STATE.lock(|state| state.borrow().snapshot().gate_open_us);
        }
        status
    };
    let mut now = T0;
    let jobs = usb_ids.len() + 1;
    for step in 0..jobs {
        assert!(transmit.as_mut().poll(&mut cx).is_pending());
        let job = RADIO_JOBS.lock().unwrap().remove(0);
        assert!(RADIO_JOBS.lock().unwrap().is_empty(), "one job at a time");
        let origin_usb = step < usb_ids.len();
        assert_eq!(
            (job.usb, job.epoch),
            (origin_usb, if origin_usb { 0 } else { BLE })
        );
        assert_eq!(job.bytes, packet);
        let request = if origin_usb { usb_ids[step] } else { 101 };
        let status = work(now, job);
        trace.push(trace_line(now - T0, origin_usb, request, status));
        expected.insert(request, (origin_usb, status));
        lp_rs_tx_done(status, 0);
        now += if step == 0 { 5_000 } else { 250_000 };
        NOW.store(now, Ordering::Relaxed);
    }
    assert!(transmit.as_mut().poll(&mut cx).is_pending());
    assert!(RADIO_JOBS.lock().unwrap().is_empty());
    assert!(!TX_POOL.has_leases());

    let results = take_replies();
    assert_eq!(results.len(), expected.len());
    for (from_usb, kind, id, record) in &results {
        assert_eq!(*kind, wire::ctg1::RESULT);
        assert_eq!(
            expected.remove(id),
            Some((*from_usb, result_status(record))),
            "id {id}"
        );
    }
    assert!(expected.is_empty());
    // The first request closes the gate. The next two meet it with waits that differ by
    // exactly the 250 ms that elapsed between them.
    assert!(waits.len() >= 2, "expected two deferrals, saw {waits:?}");
    assert_eq!(waits[0] - waits[1], 250);

    // The deferred BLE producer resubmits once the gate is open again.
    now = open_us.unwrap().max(now) + 1_000;
    NOW.store(now, Ordering::Relaxed);
    assert!(feed(&submit_record(102, &packet), false));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    assert!(transmit.as_mut().poll(&mut cx).is_pending());
    let job = RADIO_JOBS.lock().unwrap().remove(0);
    assert_eq!(job.expires_us, now + 1_000_000);
    let status = lp_rs_dcc_gate(job.bytes.len() as u32, now) as i32;
    assert_eq!(status, wire::OK);
    trace.push(trace_line(now - T0, false, 102, status));
    driver_calls += 1;
    lp_rs_tx_done(status, 0);
    assert!(transmit.as_mut().poll(&mut cx).is_pending());
    let resubmitted = take_replies();
    assert_eq!(resubmitted.len(), 1);
    assert_eq!((resubmitted[0].0, resubmitted[0].2), (false, 102));
    assert_eq!(result_status(&resubmitted[0].3), wire::OK);
    assert!(driver_calls >= 2);

    // After the load the profile and the allowed features are back to the idle state.
    assert!(feed(&discover_record(900), true));
    assert!(usb.as_mut().poll(&mut cx).is_pending());
    assert!(feed(&discover_record(901), false));
    assert!(ble.as_mut().poll(&mut cx).is_pending());
    let after = take_replies();
    assert_eq!(after.len(), 2);
    for (index, reply) in after.iter().enumerate() {
        assert_eq!(reply.3, idle[index].3, "capabilities after load");
    }

    assert!(!TX_POOL.has_leases() && !USB_INPUT.has_leases() && !BLE_INPUT.has_leases());
    DCC_STATE.lock(|state| *state.borrow_mut() = crate::dcc::Gate::new());
    trace.push(format!("{{\"driver_calls\":{driver_calls}}}"));
    write_trace(TRACE, &trace);
    NOW.store(DEFAULT_NOW, Ordering::Relaxed);
}

mod lifetime_tests {
    fn gn_packet(basic: u8, encoded_lifetime: u8) -> Vec<u8> {
        super::lab_gn_frame(36, basic, encoded_lifetime)
    }

    #[test]
    fn lab_geonetworking_deadline_uses_lifetime_from_first_ctg1_byte() {
        let short = gn_packet(0x11, 2 << 2);
        assert_eq!(
            super::wire::geonetworking_lifetime_us(&short),
            Some(100_000)
        );
        assert_eq!(
            super::bounded_tx_deadline_us(1_000_000, &short, true),
            100_000
        );
        assert_eq!(
            super::bounded_tx_deadline_us(1_000_000, &short, false),
            1_000_000
        );

        let long = gn_packet(0x12, (3 << 2) | 1);
        assert_eq!(
            super::wire::geonetworking_lifetime_us(&long),
            Some(3_000_000)
        );
        assert_eq!(
            super::bounded_tx_deadline_us(1_000_000, &long, true),
            1_000_000
        );

        // Exact Basic Header emitted by Awareness.swift for normal one-second SHB.
        let awareness = gn_packet(0x11, 5);
        assert_eq!(&awareness[32..], &[0x11, 0, 5, 1]);
        assert_eq!(
            super::wire::geonetworking_lifetime_us(&awareness),
            Some(1_000_000)
        );
        assert_eq!(
            super::wire::geonetworking_lifetime_us(&awareness[..35]),
            None
        );
        for (lt, micros) in [(0x04, 50_000), (0x06, 10_000_000), (0xff, 6_300_000_000)] {
            let frame = gn_packet(0x12, lt);
            assert_eq!(super::wire::geonetworking_lifetime_us(&frame), Some(micros));
        }
        let zero = gn_packet(0x11, 0);
        assert_eq!(super::bounded_tx_deadline_us(1_000_000, &zero, true), 0);
    }

    #[test]
    fn lifetime_cap_ignores_non_geonetworking_payloads() {
        let mut raw = gn_packet(0x11, 1);
        raw[24] = 0;
        assert_eq!(super::wire::geonetworking_lifetime_us(&raw), None);
        let unknown = gn_packet(0x13, 1);
        assert_eq!(super::wire::geonetworking_lifetime_us(&unknown), None);
        let control = gn_packet(0x11, 1);
        let mut control = control;
        control[0] = 0x00;
        assert_eq!(super::wire::geonetworking_lifetime_us(&control), None);
    }

    #[test]
    fn record_deadline_is_not_extended_by_fragmentation() {
        let mut clock = super::RecordClock::default();
        assert_eq!(clock.observe(0, 10), None);
        assert_eq!(clock.observe(1, 21), None);
        assert_eq!(clock.observe(1, 999_999), None);
        assert_eq!(clock.observe(0, 1_000_025), Some(1_000_021));
        assert_eq!(clock.observe(0, 1_000_026), None);
        clock.observe(2, 1_000_027);
        assert_eq!(clock.observe(0, 1_000_027), Some(2_000_027));
    }

    #[test]
    fn fragmented_submit_preserves_the_original_lifetime_through_the_wire_parser() {
        if super::config::RX_ONLY {
            return;
        }
        for (basic, lifetime, expected_us) in [(0x11, 0x04, 50_000), (0x12, 0x05, 1_000_000)] {
            let mut packet = gn_packet(basic, lifetime);
            packet[33] = 0xff; // This byte does not encode the lifetime.
            let mut decoded = b"CTG1\x01\x02\x10\x00".to_vec();
            decoded.extend_from_slice(&123u32.to_le_bytes());
            decoded.extend_from_slice(&(packet.len() as u16).to_le_bytes());
            decoded.extend_from_slice(&0u16.to_le_bytes());
            decoded.extend_from_slice(&packet);
            let encoded = super::record(&decoded);

            let first = 100_000;
            let last = first + expected_us;
            let mut clock = super::RecordClock::default();
            let mut decoder = super::Decoder::new();
            let mut parsed = 0;
            for (index, byte) in encoded.into_iter().enumerate() {
                let now = if index < 8 { first } else { last };
                let expiry = clock.observe(byte, now);
                let Some(record) = decoder.push(byte) else {
                    continue;
                };
                let super::Request::Transmit { id, packet, .. } =
                    super::wire::parse_record(record, true)
                else {
                    panic!("expected a valid fragmented submit");
                };
                assert_eq!(id, 123);
                let deadline = super::bounded_tx_deadline_us(expiry.unwrap(), packet, true);
                assert_eq!(deadline, last);
                assert!(now >= deadline);
                parsed += 1;
            }
            assert_eq!(parsed, 1);
        }
    }

    #[test]
    fn configured_task_arena_has_enough_space() {
        let capacity = if super::MAX_PACKET <= 2352 {
            16384
        } else {
            32768
        };
        assert!(super::lp_rs_task_storage_bytes() <= capacity);
    }
}

mod routing {
    use super::*;
    pub(super) static USB_CALLS: AtomicU32 = AtomicU32::new(0);
    pub(super) static BLE_CALLS: AtomicU32 = AtomicU32::new(0);
    /// Control replies by transport (true for USB), for tests that correlate request ids.
    pub(super) static REPLIES: std::sync::Mutex<Vec<(bool, Vec<u8>)>> =
        std::sync::Mutex::new(Vec::new());

    fn keep(usb: bool, data: *const u8, len: usize) {
        // SAFETY: the runtime passes a live, initialized reply slice for this call.
        let bytes = unsafe { core::slice::from_raw_parts(data, len) }.to_vec();
        REPLIES.lock().unwrap().push((usb, bytes));
    }

    #[export_name = "lp_platform_emit"]
    extern "C" fn mock_emit(data: *const u8, len: usize, control: bool, usb_only: bool) -> u32 {
        USB_CALLS.fetch_add(if control && usb_only { 1 } else { 100 }, Ordering::Relaxed);
        if control && usb_only {
            keep(true, data, len);
        }
        0
    }

    #[export_name = "lp_platform_ble_reply"]
    extern "C" fn mock_reply(data: *const u8, len: usize, epoch: u32) -> bool {
        BLE_CALLS.fetch_add(1, Ordering::Relaxed);
        keep(false, data, len);
        epoch == 42
    }

    #[test]
    fn replies_never_fall_back_to_another_transport() {
        let _guard = super::SERIAL.lock().unwrap();
        USB_CALLS.store(0, Ordering::Relaxed);
        BLE_CALLS.store(0, Ordering::Relaxed);
        let mut out = [0; MAX_ENCODED];
        Origin::Usb.reject(&mut out, 1, wire::INVALID_SIZE, 0);
        Origin::Ble(42).reject(&mut out, 1, wire::NO_MEM, 3);
        Origin::Ble(41).reply(&out[..26]);
        assert_eq!(USB_CALLS.load(Ordering::Relaxed), 1);
        assert_eq!(BLE_CALLS.load(Ordering::Relaxed), 2);
        assert_eq!(LP_BLE_OUTPUT_DROPS.load(Ordering::Relaxed), 1);
        assert_eq!(LP_OUTPUT_DROPS.load(Ordering::Relaxed), 1);
    }
}
