//! Bounded pools and queues between IDF callbacks and the executor tasks,
//! and the per-origin reply path.
use super::*;

pub(super) type Mutex = CriticalSectionRawMutex;

pub(super) struct Packet {
    pub(super) meta: CaptureMeta,
    pub(super) len: usize,
    pub(super) bytes: [u8; MAX_PACKET],
}
impl Packet {
    pub(super) const fn new() -> Self {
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
pub(super) enum Origin {
    Usb,
    Ble(u32),
}

impl Origin {
    pub(super) fn reply(self, bytes: &[u8]) {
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

    pub(super) fn reject(self, out: &mut [u8], id: u32, status: i32, len: u16) {
        let n = wire::encode_result(out, id, status, len, &[]).expect("bounded TX error");
        self.reply(&out[..n]);
    }
}

pub(super) struct Tx {
    pub(super) expires_us: i64,
    pub(super) origin: Origin,
    pub(super) id: u32,
    pub(super) flags: u16,
    pub(super) len: usize,
    pub(super) bytes: [u8; MAX_PACKET],
}
impl Tx {
    pub(super) const fn new() -> Self {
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
pub(super) struct Chunk {
    pub(super) received_us: i64,
    pub(super) len: usize,
    pub(super) epoch: u32,
    pub(super) link_epoch: u32,
    pub(super) bytes: [u8; 512],
}
impl Chunk {
    pub(super) const fn new() -> Self {
        Self {
            len: 0,
            received_us: 0,
            epoch: 0,
            link_epoch: 0,
            bytes: [0; 512],
        }
    }
}

pub(super) static RX_POOL: Pool<Packet, { config::RX_POOL }> =
    Pool::new([const { Slot::new(Packet::new()) }; config::RX_POOL]);
pub(super) static TX_POOL: Pool<Tx, { config::TX_POOL }> =
    Pool::new([const { Slot::new(Tx::new()) }; config::TX_POOL]);
pub(super) static USB_INPUT: Pool<Chunk, 4> = Pool::new([const { Slot::new(Chunk::new()) }; 4]);
pub(super) static BLE_INPUT: Pool<Chunk, 4> = Pool::new([const { Slot::new(Chunk::new()) }; 4]);
pub(super) static CAPTURES: Channel<Mutex, Lease<Packet>, { config::RX_POOL }> = Channel::new();
pub(super) static TRANSMITS: Channel<Mutex, Lease<Tx>, { config::TX_POOL }> = Channel::new();
pub(super) static USB_CHUNKS: Channel<Mutex, Lease<Chunk>, 4> = Channel::new();
pub(super) static BLE_CHUNKS: Channel<Mutex, Lease<Chunk>, 4> = Channel::new();
pub(super) static BLE_EPOCH: AtomicU32 = AtomicU32::new(0);
pub(super) static ENROLL_DONE: Signal<Mutex, i32> = Signal::new();
pub(super) static TX_DONE: Signal<Mutex, (i32, u16)> = Signal::new();
pub(super) static STATS_TICK: Signal<Mutex, ()> = Signal::new();
pub(super) static MESSAGE_FAMILY_COUNTS: [AtomicU32; message_family::COUNT] =
    [const { AtomicU32::new(0) }; message_family::COUNT];
pub(super) static DCC_STATE: embassy_sync::blocking_mutex::Mutex<Mutex, RefCell<crate::dcc::Gate>> =
    embassy_sync::blocking_mutex::Mutex::new(RefCell::new(crate::dcc::Gate::new()));

pub(super) const EMIT_USB_DROPPED: u32 = 0x01;
pub(super) const EMIT_BLE_DROPPED: u32 = 0x02;

pub(super) fn emit(bytes: &[u8], control: bool, usb_only: bool) -> u32 {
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
pub(super) fn emit_capture(bytes: &[u8]) {
    let dropped = emit(bytes, false, false);
    if dropped & EMIT_USB_DROPPED != 0 {
        LP_USB_CAPTURE_DROPS.fetch_add(1, Ordering::Relaxed);
    }
    if dropped & EMIT_BLE_DROPPED != 0 {
        LP_BLE_CAPTURE_DROPS.fetch_add(1, Ordering::Relaxed);
    }
}
