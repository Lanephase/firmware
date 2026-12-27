//! Entry points the IDF platform calls. Each only copies into a bounded pool,
//! updates a counter or signals a task.
use super::*;

/// Copy the since-boot receive counts in CAM, DENM, MAPEM, SPATEM, IVIM,
/// Other order. A null output pointer is ignored.
#[no_mangle]
pub unsafe extern "C" fn lp_settings_counts(counts: *mut u32) {
    if counts.is_null() {
        return;
    }
    for (index, counter) in MESSAGE_FAMILY_COUNTS.iter().enumerate() {
        // SAFETY: the C caller provides storage for six u32 values. The null
        // case is handled above, and each write is within that array.
        unsafe { counts.add(index).write(counter.load(Ordering::Relaxed)) };
    }
}

/// Called only by the Wi-Fi task, with a valid FCS-free slice for this call.
#[no_mangle]
pub(super) unsafe extern "C" fn lp_rs_capture(
    data: *const u8,
    len: usize,
    timestamp: u64,
    rssi: i8,
    kind: u8,
    state: u8,
) {
    if RECOVERY.load(Ordering::Acquire) || data.is_null() || state != 0 || kind == 3 {
        return;
    }
    if len > MAX_PACKET {
        LP_RX_TOO_LARGE.fetch_add(1, Ordering::Relaxed);
        return;
    }
    let bytes = unsafe { core::slice::from_raw_parts(data, len) };
    if config::BROADCAST_ONLY && !wire::is_broadcast(bytes) {
        return;
    }
    #[cfg(target_os = "none")]
    {
        extern "C" {
            fn lp_logger_capture(data: *const u8, len: usize, rssi: i8);
        }
        // SAFETY: the logger copies synchronously into a bounded queue.
        unsafe { lp_logger_capture(data, len, rssi) };
    }
    let family = message_family::classify(bytes);
    LP_WIFI_RX_PACKETS.fetch_add(1, Ordering::Relaxed);
    let Some(mut packet) = RX_POOL.try_acquire() else {
        LP_RX_NO_BUFFER.fetch_add(1, Ordering::Relaxed);
        return;
    };
    packet.meta = CaptureMeta {
        timestamp_us: timestamp,
        rssi,
        wifi_type: kind,
        rx_state: state,
    };
    packet.len = len;
    packet.bytes[..len].copy_from_slice(bytes);
    // Queue capacity equals pool capacity, so an acquired slot always fits.
    if CAPTURES.try_send(packet).is_err() {
        LP_RX_NO_BUFFER.fetch_add(1, Ordering::Relaxed);
    } else {
        LP_CAPTURE_PACKETS.fetch_add(1, Ordering::Relaxed);
        MESSAGE_FAMILY_COUNTS[family as usize].fetch_add(1, Ordering::Relaxed);
    }
}

#[no_mangle]
pub(super) unsafe extern "C" fn lp_rs_input(
    data: *const u8,
    len: usize,
    usb: bool,
    link_epoch: u32,
) -> bool {
    if data.is_null() || len > 512 {
        return false;
    }
    let pool = if usb { &USB_INPUT } else { &BLE_INPUT };
    let queue = if usb { &USB_CHUNKS } else { &BLE_CHUNKS };
    let Some(mut chunk) = pool.try_acquire() else {
        return false;
    };
    chunk.received_us = unsafe { esp_timer_get_time() };
    chunk.len = len;
    chunk.link_epoch = link_epoch;
    chunk.epoch = if usb {
        0
    } else {
        BLE_EPOCH.load(Ordering::Acquire)
    };
    chunk.bytes[..len].copy_from_slice(unsafe { core::slice::from_raw_parts(data, len) });
    queue.try_send(chunk).is_ok()
}

/// Called on BLE disconnect and any rejected chunk; generations prevent a
/// partial record from one connection being completed by another connection.
#[no_mangle]
pub(super) extern "C" fn lp_rs_ble_reset() {
    BLE_EPOCH.fetch_add(1, Ordering::AcqRel);
}
#[no_mangle]
pub(super) extern "C" fn lp_rs_ble_gap() {
    lp_rs_ble_reset();
    LP_BLE_INPUT_DROPS.fetch_add(1, Ordering::Relaxed);
}
#[no_mangle]
pub(super) extern "C" fn lp_rs_enroll_done(status: i32) {
    ENROLL_DONE.signal(status);
}
#[no_mangle]
pub(super) extern "C" fn lp_rs_tx_done(status: i32, report: u16) {
    TX_DONE.signal((status, report));
}

#[no_mangle]
pub extern "C" fn lp_rs_dcc_radio_queue(depth: u32, capacity: u32) {
    dcc_telemetry::publish_queue(depth, capacity);
}

#[no_mangle]
pub extern "C" fn lp_rs_dcc_radio_enqueued() {
    dcc_telemetry::publish_enqueued();
}

#[no_mangle]
pub extern "C" fn lp_rs_dcc_tx_result(status: i32) {
    dcc_telemetry::publish_tx_result(status);
}

pub(super) fn ingest_cbr_sample(
    sequence: u32,
    busy_us: u32,
    sample_end_us: i64,
    now_us: i64,
    source: u8,
) -> bool {
    DCC_STATE.lock(|state| {
        let mut gate = state.borrow_mut();
        let accepted = gate.accept_sample_from(sequence, busy_us, sample_end_us, now_us, source);
        dcc_telemetry::publish_gate(gate.snapshot(), None);
        accepted
    })
}

/// Ingest a calibrated on-board CCA measurement. `sample_end_us` uses the
/// `esp_timer_get_time()` clock and marks the end of one 100 ms window.
#[no_mangle]
pub extern "C" fn lp_rs_cbr_sample(sequence: u32, busy_us: u32, sample_end_us: i64) -> bool {
    if !config::LAB_DCC || !config::DCC_CCA_CALIBRATED {
        return false;
    }
    let now_us = unsafe { esp_timer_get_time() };
    ingest_cbr_sample(
        sequence,
        busy_us,
        sample_end_us,
        now_us,
        wire::ctg1::DCC_SOURCE_CALIBRATED_CCA as u8,
    )
}

/// Called by the Lab-only radio handoff while the Wi-Fi driver mutex is held.
/// Zero admits the TX. A nonzero value is a bounded DCC deferral result.
#[no_mangle]
pub extern "C" fn lp_rs_dcc_gate(packet_len: u32, now_us: i64) -> u32 {
    if !config::LAB_DCC {
        return 0;
    }
    DCC_STATE.lock(|state| {
        let mut gate = state.borrow_mut();
        let status = gate.admit(packet_len, now_us);
        dcc_telemetry::publish_gate(gate.snapshot(), Some(status == 0));
        status
    })
}

#[no_mangle]
pub(super) extern "C" fn lp_rs_statistics_tick() {
    STATS_TICK.signal(());
}

/// Encode a response in the logger worker, without using the radio or BLE queues.
///
/// # Safety
/// Caller provides disjoint buffers of cap writable and len readable bytes.
#[cfg(target_os = "none")]
#[no_mangle]
pub unsafe extern "C" fn lp_encode_usb_log(
    out: *mut u8,
    cap: usize,
    id: u32,
    offset: u32,
    data: *const u8,
    len: usize,
) -> usize {
    // SAFETY: the worker owns these distinct static buffers during the call.
    let output = unsafe { core::slice::from_raw_parts_mut(out, cap) };
    let input = unsafe { core::slice::from_raw_parts(data, len) };
    wire::encode_usb_log(output, id, offset, input).unwrap_or(0)
}
