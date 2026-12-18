//! Embassy owns application work. ESP-IDF callbacks only copy into bounded
//! pools and wake tasks. No parsing, transport writes, or radio TX in RX callbacks.
use crate::{
    config,
    pool::{Lease, Pool, Slot},
    protocol::{self as wire, CaptureMeta, Decoder, Request, MAX_ENCODED, MAX_PACKET},
    tx_timing::{bounded_tx_deadline_us, RecordClock},
};
use core::{
    cell::RefCell,
    ffi::c_void,
    sync::atomic::{AtomicU32, Ordering},
};
use embassy_executor::raw::Executor;
use embassy_sync::{
    blocking_mutex::raw::CriticalSectionRawMutex, channel::Channel, signal::Signal,
};
use static_cell::StaticCell;

mod dcc_telemetry;
mod message_family;

type Mutex = CriticalSectionRawMutex;

unsafe extern "C" {
    fn lp_platform_start() -> i32;
    fn lp_platform_wait();
    fn lp_platform_wake();
    fn lp_platform_input_consumed();
    fn lp_platform_emit(data: *const u8, len: usize, control: bool, usb_only: bool) -> u32;
    fn lp_platform_stats(out: *mut PlatformStats);
    fn esp_timer_get_time() -> i64;
    fn lp_update_pending() -> bool;
    fn lp_platform_tx(
        data: *const u8,
        len: usize,
        system_sequence: bool,
        report: bool,
        usb: bool,
        epoch: u32,
        expires_us: i64,
    );
    fn lp_platform_enroll();
    fn lp_lab_credentials(epoch: u32, op: u8, data: *const u8, length: usize, out: *mut u8) -> u8;
    fn lp_platform_slot() -> u32;
    fn lp_ble_credential_ready(epoch: u32) -> bool;
    fn lp_platform_display() -> bool;
    fn lp_platform_identity(version: *mut u8) -> u8;
    fn lp_platform_update(
        usb: bool,
        epoch: u32,
        operation: u8,
        value: u32,
        data: *const u8,
        length: usize,
    ) -> i32;
    fn lp_platform_ble_reply(data: *const u8, len: usize, epoch: u32) -> bool;
    fn lp_platform_update_expire();
    fn lp_platform_ui_packets(pps: u32);
    fn lp_platform_led();
    fn lp_platform_enter() -> u32;
    fn lp_platform_exit(state: u32);
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct PlatformStats {
    uptime_ms: u32,
    usb_bytes_total: u32,
    ble_bytes_total: u32,
    ble_notifications_total: u32,
    usb_partial_drops_total: u32,
    ble_notify_failures_total: u32,
    usb_capture_packets_total: u32,
    ble_capture_packets_total: u32,
    flags: u32,
    usb_queue_depth: u32,
    usb_queue_capacity: u32,
    ble_queue_depth: u32,
    ble_queue_capacity: u32,
    ble_mtu: u32,
    ble_conn_interval: u32,
    ble_conn_latency: u32,
    ble_supervision_timeout: u32,
    ble_tx_phy: u32,
    ble_rx_phy: u32,
}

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

struct Packet {
    meta: CaptureMeta,
    len: usize,
    bytes: [u8; MAX_PACKET],
}
impl Packet {
    const fn new() -> Self {
        Self {
            meta: CaptureMeta {
                timestamp_us: 0,
                rssi: 0,
                wifi_type: 0,
                rx_state: 0,
            },
            len: 0,
            bytes: [0; MAX_PACKET],
        }
    }
}
#[derive(Clone, Copy)]
enum Origin {
    Usb,
    Ble(u32),
}

impl Origin {
    fn reply(self, bytes: &[u8]) {
        match self {
            Self::Usb => {
                emit(bytes, true, true);
            }
            Self::Ble(epoch) => {
                if !unsafe { lp_platform_ble_reply(bytes.as_ptr(), bytes.len(), epoch) } {
                    LP_BLE_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
                    LP_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
                }
            }
        }
    }

    fn reject(self, out: &mut [u8], id: u32, status: i32, len: u16) {
        let n = wire::encode_result(out, id, status, len, &[]).expect("bounded TX error");
        self.reply(&out[..n]);
    }
}

struct Tx {
    expires_us: i64,
    origin: Origin,
    id: u32,
    flags: u16,
    len: usize,
    bytes: [u8; MAX_PACKET],
}
impl Tx {
    const fn new() -> Self {
        Self {
            expires_us: 0,
            origin: Origin::Usb,
            id: 0,
            flags: 0,
            len: 0,
            bytes: [0; MAX_PACKET],
        }
    }
}
struct Chunk {
    received_us: i64,
    len: usize,
    epoch: u32,
    link_epoch: u32,
    bytes: [u8; 512],
}
impl Chunk {
    const fn new() -> Self {
        Self {
            len: 0,
            received_us: 0,
            epoch: 0,
            link_epoch: 0,
            bytes: [0; 512],
        }
    }
}

static RX_POOL: Pool<Packet, { config::RX_POOL }> =
    Pool::new([const { Slot::new(Packet::new()) }; config::RX_POOL]);
static TX_POOL: Pool<Tx, { config::TX_POOL }> =
    Pool::new([const { Slot::new(Tx::new()) }; config::TX_POOL]);
static USB_INPUT: Pool<Chunk, 4> = Pool::new([const { Slot::new(Chunk::new()) }; 4]);
static BLE_INPUT: Pool<Chunk, 4> = Pool::new([const { Slot::new(Chunk::new()) }; 4]);
static CAPTURES: Channel<Mutex, Lease<Packet>, { config::RX_POOL }> = Channel::new();
static TRANSMITS: Channel<Mutex, Lease<Tx>, { config::TX_POOL }> = Channel::new();
static USB_CHUNKS: Channel<Mutex, Lease<Chunk>, 4> = Channel::new();
static BLE_CHUNKS: Channel<Mutex, Lease<Chunk>, 4> = Channel::new();
static BLE_EPOCH: AtomicU32 = AtomicU32::new(0);
static ENROLL_DONE: Signal<Mutex, i32> = Signal::new();
static TX_DONE: Signal<Mutex, (i32, u16)> = Signal::new();
static STATS_TICK: Signal<Mutex, ()> = Signal::new();
static MESSAGE_FAMILY_COUNTS: [AtomicU32; message_family::COUNT] =
    [const { AtomicU32::new(0) }; message_family::COUNT];
static DCC_STATE: embassy_sync::blocking_mutex::Mutex<Mutex, RefCell<crate::dcc::Gate>> =
    embassy_sync::blocking_mutex::Mutex::new(RefCell::new(crate::dcc::Gate::new()));

// Symbols intentionally retained for debugger inspection without contaminating
// the Android binary byte stream with logs.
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

const EMIT_USB_DROPPED: u32 = 0x01;
const EMIT_BLE_DROPPED: u32 = 0x02;
const CAPTURE_BURST_BEFORE_YIELD: u8 = 4;
const INPUT_BURST_BEFORE_YIELD: u8 = 4;

fn emit(bytes: &[u8], control: bool, usb_only: bool) -> u32 {
    let dropped = unsafe { lp_platform_emit(bytes.as_ptr(), bytes.len(), control, usb_only) };
    if dropped & EMIT_USB_DROPPED != 0 {
        LP_USB_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
        LP_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
    }
    if dropped & EMIT_BLE_DROPPED != 0 {
        LP_BLE_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
        LP_OUTPUT_DROPS.fetch_add(1, Ordering::Relaxed);
    }
    dropped
}
fn emit_capture(bytes: &[u8]) {
    let dropped = emit(bytes, false, false);
    if dropped & EMIT_USB_DROPPED != 0 {
        LP_USB_CAPTURE_DROPS.fetch_add(1, Ordering::Relaxed);
    }
    if dropped & EMIT_BLE_DROPPED != 0 {
        LP_BLE_CAPTURE_DROPS.fetch_add(1, Ordering::Relaxed);
    }
}
/// Called only by the Wi-Fi task, with a valid FCS-free slice for this call.
#[no_mangle]
unsafe extern "C" fn lp_rs_capture(
    data: *const u8,
    len: usize,
    timestamp: u64,
    rssi: i8,
    kind: u8,
    state: u8,
) {
    if data.is_null() || state != 0 || kind == 3 {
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
unsafe extern "C" fn lp_rs_input(data: *const u8, len: usize, usb: bool, link_epoch: u32) -> bool {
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
extern "C" fn lp_rs_ble_reset() {
    BLE_EPOCH.fetch_add(1, Ordering::AcqRel);
}
#[no_mangle]
extern "C" fn lp_rs_ble_gap() {
    lp_rs_ble_reset();
    LP_BLE_INPUT_DROPS.fetch_add(1, Ordering::Relaxed);
}
#[no_mangle]
extern "C" fn lp_rs_enroll_done(status: i32) {
    ENROLL_DONE.signal(status);
}
#[no_mangle]
extern "C" fn lp_rs_tx_done(status: i32, report: u16) {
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

fn ingest_cbr_sample(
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
extern "C" fn lp_rs_statistics_tick() {
    STATS_TICK.signal(());
}

#[embassy_executor::task]
async fn captures() {
    let mut out = [0; MAX_ENCODED];
    let mut seq = 0u32;
    let mut burst = 0u8;
    loop {
        let slot = CAPTURES.receive().await;
        let n = wire::encode_capture(
            &mut out,
            seq,
            config::FREQUENCY,
            slot.meta,
            &slot.bytes[..slot.len],
        )
        .expect("bounded capture");
        seq = seq.wrapping_add(1);
        drop(slot); // Return scarce Wi-Fi memory before handing off to transports.
        emit_capture(&out[..n]);
        unsafe { lp_platform_led() };
        burst += 1;
        if burst == CAPTURE_BURST_BEFORE_YIELD {
            burst = 0;
            embassy_futures::yield_now().await;
        }
    }
}

#[embassy_executor::task(pool_size = 2)]
async fn input(usb: bool) {
    let queue = if usb { &USB_CHUNKS } else { &BLE_CHUNKS };
    let mut decoder = Decoder::new();
    let mut clock = RecordClock::default();
    let mut epoch = 0;
    let mut link_epoch = 0;
    let mut out = [0; MAX_ENCODED];
    let mut burst = 0u8;
    loop {
        let chunk = queue.receive().await;
        // Epoch changes invalidate any partial old record. A fresh connection
        // may start at its first byte; lost chunks require resync, see BLE shim.
        if chunk.epoch != epoch || chunk.link_epoch != link_epoch {
            decoder.reset();
            clock = RecordClock::default();
            epoch = chunk.epoch;
            link_epoch = chunk.link_epoch;
        }
        let origin = if usb {
            Origin::Usb
        } else {
            Origin::Ble(link_epoch)
        };
        for &byte in &chunk.bytes[..chunk.len] {
            let expires = clock.observe(byte, chunk.received_us);
            let Some(decoded) = decoder.push(byte) else {
                continue;
            };
            match wire::parse_record(decoded, usb) {
                Request::Transmit { id, flags, packet } => {
                    let expires_us =
                        bounded_tx_deadline_us(expires.unwrap_or(0), packet, config::LAB_DCC);
                    if unsafe { lp_update_pending() } {
                        origin.reject(&mut out, id, wire::INVALID_STATE, packet.len() as u16);
                    } else if unsafe { esp_timer_get_time() } >= expires_us {
                        origin.reject(&mut out, id, wire::TIMEOUT, packet.len() as u16);
                    } else if let Some(mut tx) = TX_POOL.try_acquire() {
                        tx.expires_us = expires_us;
                        tx.origin = origin;
                        tx.id = id;
                        tx.flags = flags;
                        tx.len = packet.len();
                        tx.bytes[..packet.len()].copy_from_slice(packet);
                        if TRANSMITS.try_send(tx).is_err() {
                            origin.reject(&mut out, id, wire::NO_MEM, packet.len() as u16);
                        }
                    } else {
                        origin.reject(&mut out, id, wire::NO_MEM, packet.len() as u16);
                    }
                }
                Request::Reject { id, len, status } => origin.reject(&mut out, id, status, len),
                Request::Enroll => {
                    unsafe { lp_platform_enroll() };
                    let status = ENROLL_DONE.wait().await;
                    let n = wire::encode_enrollment(&mut out, status).unwrap();
                    let _ = emit(&out[..n], true, true);
                }
                Request::Credentials { id, op, payload } => {
                    let mut body = [0; 196];
                    let status = if usb || unsafe { lp_update_pending() } || TX_POOL.has_leases() {
                        1
                    } else {
                        // Synchronous call on the executor. The C boundary checks owner, MITM and epoch.
                        unsafe {
                            lp_lab_credentials(
                                link_epoch,
                                op,
                                payload.as_ptr(),
                                payload.len(),
                                body.as_mut_ptr(),
                            )
                        }
                    };
                    decoder.clear_sensitive();
                    let n = wire::encode_credentials(&mut out, id, op, status, &body)
                        .expect("bounded credential reply");
                    origin.reply(&out[..n]);
                }
                Request::Discover { id } => {
                    let mut version = [0; 32];
                    // SAFETY: the C identity writer accepts exactly 32 bytes. All
                    // remaining functions read state synchronously without retaining pointers.
                    let facts = unsafe {
                        wire::Discovery {
                            profile: lp_platform_identity(version.as_mut_ptr()),
                            slot: lp_platform_slot(),
                            display: lp_platform_display(),
                            certificates: !usb && config::LAB_CREDENTIALS,
                            authenticated: !usb && lp_ble_credential_ready(link_epoch),
                            busy: lp_update_pending() || TX_POOL.has_leases(),
                        }
                    };
                    if let Ok(n) = wire::encode_capabilities(&mut out, id, facts) {
                        origin.reply(&out[..n]);
                    }
                }
                Request::DccDiagnostics { id, major, minor } => {
                    if config::LAB_DCC && !config::RX_ONLY {
                        let now_us = unsafe { esp_timer_get_time() };
                        let snapshot = dcc_telemetry::snapshot(now_us);
                        if let Ok(n) =
                            wire::encode_dcc_snapshot(&mut out, id, major, minor, snapshot)
                        {
                            origin.reply(&out[..n]);
                        }
                    }
                }
                Request::Identity { id } => {
                    let mut version = [0; 32];
                    let profile = unsafe { lp_platform_identity(version.as_mut_ptr()) };
                    let n = wire::encode_identity(&mut out, id, profile, &version).unwrap();
                    origin.reply(&out[..n]);
                }
                Request::Update {
                    id,
                    operation,
                    value,
                    data,
                } => {
                    // Both input tasks share one executor. The IDF updater
                    // binds the flash handle to one transport and session.
                    // Only these executor tasks change the TX pool. The lease
                    // remains live through the synchronous driver hand-off.
                    let status = if operation == 1 && TX_POOL.has_leases() {
                        wire::INVALID_STATE
                    } else {
                        unsafe {
                            lp_platform_update(
                                usb,
                                link_epoch,
                                operation,
                                value,
                                data.as_ptr(),
                                data.len(),
                            )
                        }
                    };
                    let n = wire::encode_update_result(&mut out, id, status).unwrap();
                    origin.reply(&out[..n]);
                }
                Request::CbrSample { sequence, busy_us } => {
                    if config::LAB_DCC && !config::DCC_CCA_CALIBRATED {
                        let now_us = unsafe { esp_timer_get_time() };
                        let _ = ingest_cbr_sample(
                            sequence,
                            busy_us,
                            chunk.received_us,
                            now_us,
                            wire::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
                        );
                    }
                }
                Request::Ignore => {}
            }
        }
        drop(chunk);
        if usb {
            unsafe { lp_platform_input_consumed() };
        }
        burst += 1;
        if burst == INPUT_BURST_BEFORE_YIELD {
            burst = 0;
            embassy_futures::yield_now().await;
        }
    }
}

fn rate_per_second(current: u32, previous: u32, sample_ms: u32) -> u32 {
    let delta = current.wrapping_sub(previous) as u64;
    ((delta * 1000) / u64::from(sample_ms.max(1))).min(u64::from(u32::MAX)) as u32
}

#[embassy_executor::task]
async fn statistics() {
    let mut out = [0; 128];
    let mut previous = PlatformStats::default();
    let mut previous_wifi = 0u32;
    let mut previous_capture = 0u32;
    loop {
        STATS_TICK.wait().await;
        unsafe { lp_platform_update_expire() };
        let mut platform = PlatformStats::default();
        unsafe { lp_platform_stats(&mut platform) };
        let wifi = LP_WIFI_RX_PACKETS.load(Ordering::Relaxed);
        let capture = LP_CAPTURE_PACKETS.load(Ordering::Relaxed);
        let sample_ms = platform.uptime_ms.wrapping_sub(previous.uptime_ms).max(1);
        let stats = wire::Statistics {
            uptime_ms: platform.uptime_ms,
            sample_ms,
            wifi_rx_pps: rate_per_second(wifi, previous_wifi, sample_ms),
            capture_pps: rate_per_second(capture, previous_capture, sample_ms),
            usb_capture_tx_pps: rate_per_second(
                platform.usb_capture_packets_total,
                previous.usb_capture_packets_total,
                sample_ms,
            ),
            ble_capture_tx_pps: rate_per_second(
                platform.ble_capture_packets_total,
                previous.ble_capture_packets_total,
                sample_ms,
            ),
            usb_bytes_per_sec: rate_per_second(
                platform.usb_bytes_total,
                previous.usb_bytes_total,
                sample_ms,
            ),
            ble_bytes_per_sec: rate_per_second(
                platform.ble_bytes_total,
                previous.ble_bytes_total,
                sample_ms,
            ),
            ble_notifications_per_sec: rate_per_second(
                platform.ble_notifications_total,
                previous.ble_notifications_total,
                sample_ms,
            ),
            rx_no_buffer_total: LP_RX_NO_BUFFER.load(Ordering::Relaxed),
            rx_too_large_total: LP_RX_TOO_LARGE.load(Ordering::Relaxed),
            ble_input_drops_total: LP_BLE_INPUT_DROPS.load(Ordering::Relaxed),
            usb_output_drops_total: LP_USB_CAPTURE_DROPS.load(Ordering::Relaxed),
            ble_output_drops_total: LP_BLE_CAPTURE_DROPS.load(Ordering::Relaxed),
            usb_partial_write_drops_total: platform.usb_partial_drops_total,
            ble_notify_failures_total: platform.ble_notify_failures_total,
            wifi_rx_packets_total: wifi,
            capture_packets_total: capture,
            usb_capture_packets_total: platform.usb_capture_packets_total,
            ble_capture_packets_total: platform.ble_capture_packets_total,
            flags: platform.flags,
            usb_queue_depth: platform.usb_queue_depth.min(u16::MAX as u32) as u16,
            usb_queue_capacity: platform.usb_queue_capacity.min(u16::MAX as u32) as u16,
            ble_queue_depth: platform.ble_queue_depth.min(u16::MAX as u32) as u16,
            ble_queue_capacity: platform.ble_queue_capacity.min(u16::MAX as u32) as u16,
            ble_mtu: platform.ble_mtu.min(u16::MAX as u32) as u16,
            ble_conn_interval: platform.ble_conn_interval.min(u16::MAX as u32) as u16,
            ble_conn_latency: platform.ble_conn_latency.min(u16::MAX as u32) as u16,
            ble_supervision_timeout: platform.ble_supervision_timeout.min(u16::MAX as u32) as u16,
            ble_tx_phy: platform.ble_tx_phy.min(u8::MAX as u32) as u8,
            ble_rx_phy: platform.ble_rx_phy.min(u8::MAX as u32) as u8,
        };
        unsafe { lp_platform_ui_packets(stats.capture_pps) };
        previous = platform;
        previous_wifi = wifi;
        previous_capture = capture;
        if let Ok(n) = wire::encode_statistics(&mut out, stats) {
            let _ = emit(&out[..n], true, false);
        }
    }
}

#[embassy_executor::task]
async fn transmit() {
    let mut out = [0; MAX_ENCODED];
    let mut sequence = 0u16;
    loop {
        let mut tx = TRANSMITS.receive().await;
        let report = config::LAB_DCC && wire::tx_report(tx.flags, &tx.bytes[..tx.len]);
        if report {
            // Compact report requests own the MAC sequence. The signed GN bytes stay intact.
            sequence = sequence.wrapping_add(16);
            tx.bytes[22..24].copy_from_slice(&sequence.to_le_bytes());
        }
        // The dedicated IDF radio worker may block on the Wi-Fi mutex. It holds
        // this pointer only until it signals completion. This task is never canceled.
        let (usb, epoch) = match tx.origin {
            Origin::Usb => (true, 0),
            Origin::Ble(epoch) => (false, epoch),
        };
        unsafe {
            lp_platform_tx(
                tx.bytes.as_ptr(),
                tx.len,
                tx.flags & wire::TX_SYSTEM_SEQUENCE != 0,
                report,
                usb,
                epoch,
                tx.expires_us,
            )
        };
        let (status, observation) = TX_DONE.wait().await;
        let n = wire::encode_tx_report(
            &mut out,
            tx.id,
            status,
            tx.len as u16,
            &tx.bytes[..tx.len],
            tx.flags,
            observation,
        )
        .expect("bounded TX result");
        tx.origin.reply(&out[..n]);
        if status == wire::OK {
            unsafe { lp_platform_led() }
        };
        drop(tx);
    }
}

#[no_mangle]
extern "C" fn lp_rs_run() -> ! {
    static EXECUTOR: StaticCell<Executor> = StaticCell::new();
    let executor = EXECUTOR.init(Executor::new(core::ptr::null_mut::<c_void>().cast()));
    let spawner = executor.spawner();
    spawner.spawn(captures()).unwrap();
    spawner.spawn(input(true)).unwrap();
    spawner.spawn(input(false)).unwrap();
    spawner.spawn(statistics()).unwrap();
    spawner.spawn(transmit()).unwrap();
    assert_eq!(
        unsafe { lp_platform_start() },
        0,
        "platform initialization failed"
    );
    loop {
        // Only this task polls this executor, never recursively. A counting
        // notification retains wakes between poll() and the blocking wait.
        unsafe {
            executor.poll();
            lp_platform_wait();
        }
    }
}

// Account for the actual future layouts generated by the pinned Embassy macro.
// Round each task's allocation up conservatively for arena alignment. This also
// gives a debugger-readable bound without running or allocating the futures.
#[no_mangle]
pub extern "C" fn lp_rs_task_storage_bytes() -> usize {
    fn storage<F: core::future::Future + 'static>(_: F) -> usize {
        (core::mem::size_of::<embassy_executor::raw::TaskStorage<F>>() + 63) & !63
    }
    storage(__captures_task())
        + 2 * storage(__input_task(true))
        + storage(__statistics_task())
        + storage(__transmit_task())
}

#[cfg(test)]
mod tests {
    fn gn_packet(basic: u8, encoded_lifetime: u8) -> Vec<u8> {
        let mut packet = vec![0; 36];
        packet[0] = 0x08;
        packet[24..32].copy_from_slice(&[0xaa, 0xaa, 0x03, 0, 0, 0, 0x89, 0x47]);
        packet[32] = basic;
        packet[34] = encoded_lifetime;
        packet[35] = 1;
        packet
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
            decoded.extend_from_slice(&super::wire::crc32(&decoded).to_le_bytes());
            // This fixture fits in one short COBS block between each zero.
            let mut encoded = Vec::new();
            for block in decoded.split(|byte| *byte == 0) {
                encoded.push((block.len() + 1) as u8);
                encoded.extend_from_slice(block);
            }
            encoded.push(0);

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

#[cfg(test)]
mod routing_tests {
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
        let _guard = host_tests::SERIAL.lock().unwrap();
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

#[cfg(test)]
mod host_tests;
