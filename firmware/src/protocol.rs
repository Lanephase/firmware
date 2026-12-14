//! CTG1 framing, shared unchanged by USB and BLE. No hardware dependencies.
//!
//! Encoding streams header/payload/CRC directly into COBS output. There is no
//! second full-size decoded TX buffer. RX decodes COBS in-place.
pub use crate::config::MAX_PACKET;
// OTA writes must fit even on profiles with smaller capture buffers.
const MAX_UPDATE_DATA: usize = 1024;
pub const MAX_DECODED: usize = if 32 + MAX_PACKET < 20 + MAX_UPDATE_DATA {
    20 + MAX_UPDATE_DATA + 4
} else {
    32 + MAX_PACKET + 4
};
pub const MAX_ENCODED: usize = MAX_DECODED + MAX_DECODED / 254 + 2;
pub const TX_SYSTEM_SEQUENCE: u16 = 1;
pub const TX_COMPACT_RESULT: u16 = 2;
pub const OK: i32 = 0;
pub const NO_MEM: i32 = 0x101;
pub const INVALID_STATE: i32 = 0x103;
pub const NOT_SUPPORTED: i32 = 0x106;
pub const TIMEOUT: i32 = 0x107;
pub const INVALID_SIZE: i32 = 0x104;
pub const INVALID_CRC: i32 = 0x109;

const fn crc_table() -> [u32; 256] {
    let mut table = [0; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut n = 0;
        while n < 8 {
            c = (c >> 1) ^ (0xedb88320 & 0u32.wrapping_sub(c & 1));
            n += 1;
        }
        table[i] = c;
        i += 1;
    }
    table
}
const CRC_TABLE: [u32; 256] = crc_table();
fn update_crc(crc: u32, byte: u8) -> u32 {
    (crc >> 8) ^ CRC_TABLE[((crc ^ byte as u32) & 255) as usize]
}
pub fn crc32(bytes: &[u8]) -> u32 {
    !bytes.iter().fold(!0, |crc, &b| update_crc(crc, b))
}
fn u16_at(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes([b[i], b[i + 1]])
}
fn u32_at(b: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(b[i..i + 4].try_into().unwrap())
}

#[derive(Debug, PartialEq, Eq)]
pub enum Request<'a> {
    Transmit {
        id: u32,
        flags: u16,
        packet: &'a [u8],
    },
    Reject {
        id: u32,
        len: u16,
        status: i32,
    },
    Credentials {
        id: u32,
        op: u8,
        payload: &'a [u8],
    },
    Identity {
        id: u32,
    },
    Enroll,
    Update {
        id: u32,
        operation: u8,
        value: u32,
        data: &'a [u8],
    },
    Ignore,
}

pub fn parse_record(decoded: &[u8], from_usb: bool) -> Request<'_> {
    let n = decoded.len();
    if n < 12 || &decoded[..4] != b"CTG1" || decoded[4] != 1 {
        return Request::Ignore;
    }
    let header = u16_at(decoded, 6) as usize;
    let tx = decoded[5] == 2 && header == 16 && n >= 20;
    let reject = |status| Request::Reject {
        id: u32_at(decoded, 8),
        len: u16_at(decoded, 12),
        status,
    };
    if crc32(&decoded[..n - 4]) != u32_at(decoded, n - 4) {
        return if tx {
            reject(INVALID_CRC)
        } else {
            Request::Ignore
        };
    }
    if decoded[5] == 4 {
        return if from_usb && header == 12 && n == 16 && decoded[8] == 1 {
            Request::Enroll
        } else {
            Request::Ignore
        };
    }
    if decoded[5] == 11 {
        if from_usb || header != 16 || n < 20 || decoded[13..16] != [1, 0, 0] {
            return Request::Ignore;
        }
        let op = decoded[12];
        let sizes = [0, 97, 32, 192, 72, 32, 32, 32];
        if sizes.get(usize::from(op)) != Some(&(n - 20)) {
            return Request::Ignore;
        }
        return Request::Credentials {
            id: u32_at(decoded, 8),
            op,
            payload: &decoded[16..n - 4],
        };
    }
    if decoded[5] == 9 && header == 12 && n == 16 {
        return Request::Identity {
            id: u32_at(decoded, 8),
        };
    }
    if decoded[5] == 7 {
        if header != 20 || n < 24 || decoded[13..16] != [0; 3] {
            return Request::Ignore;
        }
        let data = &decoded[20..n - 4];
        let operation = decoded[12];
        if (operation == 2 && !data.is_empty() && data.len() <= MAX_UPDATE_DATA)
            || (matches!(operation, 1 | 3 | 4) && data.is_empty())
        {
            return Request::Update {
                id: u32_at(decoded, 8),
                operation,
                value: u32_at(decoded, 16),
                data,
            };
        }
        return Request::Ignore;
    }
    if !tx {
        return Request::Ignore;
    }
    let len = u16_at(decoded, 12) as usize;
    if len == 0 || len > MAX_PACKET || n != 20 + len {
        return reject(INVALID_SIZE);
    }
    // CRC protects the CTG1 transport only. TS 103 097 clauses 7.1 and 7.2
    // require a separate security entity and authorized credentials for signed
    // traffic. Neither BLE ownership nor an OTA key conveys ITS permissions.
    if crate::config::RX_ONLY {
        return reject(NOT_SUPPORTED);
    }
    Request::Transmit {
        id: u32_at(decoded, 8),
        flags: u16_at(decoded, 14),
        packet: &decoded[16..16 + len],
    }
}

/// Decoder retains partial records across arbitrary transport chunk boundaries.
/// Overflow or a lost chunk discards the *entire* record through its delimiter.
pub struct Decoder {
    bytes: [u8; MAX_ENCODED],
    len: usize,
    discarding: bool,
}
impl Default for Decoder {
    fn default() -> Self {
        Self::new()
    }
}
impl Decoder {
    pub const fn new() -> Self {
        Self {
            bytes: [0; MAX_ENCODED],
            len: 0,
            discarding: false,
        }
    }
    /// Erase both the decoded request and any residual COBS bytes after a vault command.
    pub fn clear_sensitive(&mut self) {
        for byte in &mut self.bytes {
            // SAFETY: exclusive access to initialized bytes. Prevent dead-store elimination.
            unsafe { core::ptr::write_volatile(byte, 0) };
        }
        self.reset();
    }
    pub fn gap(&mut self) {
        self.len = 0;
        self.discarding = true;
    }
    pub fn reset(&mut self) {
        self.len = 0;
        self.discarding = false;
    }
    pub fn push(&mut self, byte: u8) -> Option<&[u8]> {
        if byte != 0 {
            if !self.discarding {
                if self.len == self.bytes.len() {
                    self.gap();
                } else {
                    self.bytes[self.len] = byte;
                    self.len += 1;
                }
            }
            return None;
        }
        let n = self.len;
        self.len = 0;
        if self.discarding {
            self.discarding = false;
            return None;
        }
        if n == 0 {
            return None;
        }
        let decoded = cobs_decode_in_place(&mut self.bytes[..n])?;
        if decoded > MAX_DECODED {
            return None;
        }
        Some(&self.bytes[..decoded])
    }
}

pub fn cobs_decode_in_place(bytes: &mut [u8]) -> Option<usize> {
    let mut read = 0;
    let mut write = 0;
    while read < bytes.len() {
        let code = bytes[read] as usize;
        read += 1;
        if code == 0 || read + code - 1 > bytes.len() {
            return None;
        }
        for _ in 1..code {
            bytes[write] = bytes[read];
            write += 1;
            read += 1;
        }
        if code != 255 && read < bytes.len() {
            bytes[write] = 0;
            write += 1;
        }
    }
    Some(write)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BufferTooSmall;

struct Encoder<'a> {
    out: &'a mut [u8],
    pos: usize,
    code_pos: usize,
    code: u8,
    crc: u32,
}
impl<'a> Encoder<'a> {
    fn new(out: &'a mut [u8]) -> Result<Self, BufferTooSmall> {
        if out.is_empty() {
            return Err(BufferTooSmall);
        }
        Ok(Self {
            out,
            pos: 1,
            code_pos: 0,
            code: 1,
            crc: !0,
        })
    }
    fn raw(&mut self, b: u8) -> Result<(), BufferTooSmall> {
        if self.pos >= self.out.len() {
            return Err(BufferTooSmall);
        }
        if b == 0 {
            self.out[self.code_pos] = self.code;
            self.code_pos = self.pos;
            self.pos += 1;
            self.code = 1;
        } else {
            self.out[self.pos] = b;
            self.pos += 1;
            self.code += 1;
            if self.code == 255 {
                if self.pos >= self.out.len() {
                    return Err(BufferTooSmall);
                }
                self.out[self.code_pos] = 255;
                self.code_pos = self.pos;
                self.pos += 1;
                self.code = 1;
            }
        }
        Ok(())
    }
    fn bytes(&mut self, bytes: &[u8]) -> Result<(), BufferTooSmall> {
        for &b in bytes {
            self.crc = update_crc(self.crc, b);
            self.raw(b)?;
        }
        Ok(())
    }
    fn finish(mut self) -> Result<usize, BufferTooSmall> {
        for b in (!self.crc).to_le_bytes() {
            self.raw(b)?;
        }
        if self.pos >= self.out.len() {
            return Err(BufferTooSmall);
        }
        self.out[self.code_pos] = self.code;
        self.out[self.pos] = 0;
        Ok(self.pos + 1)
    }
}
fn header(kind: u8, len: u16) -> [u8; 8] {
    [b'C', b'T', b'G', b'1', 1, kind, len as u8, (len >> 8) as u8]
}

pub fn encode_credentials(
    out: &mut [u8],
    id: u32,
    op: u8,
    status: u8,
    body: &[u8; 196],
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(12, 16))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&[op, 1, status, 0])?;
    e.bytes(body)?;
    e.finish()
}

pub fn encode_identity(
    out: &mut [u8],
    id: u32,
    profile: u8,
    version: &[u8; 32],
) -> Result<usize, BufferTooSmall> {
    let mut encoder = Encoder::new(out)?;
    encoder.bytes(&header(10, 48))?;
    encoder.bytes(&id.to_le_bytes())?;
    encoder.bytes(&[profile, 0, 0, 0])?;
    encoder.bytes(version)?;
    encoder.finish()
}

pub fn encode_update_result(out: &mut [u8], id: u32, status: i32) -> Result<usize, BufferTooSmall> {
    let mut encoder = Encoder::new(out)?;
    encoder.bytes(&header(8, 16))?;
    encoder.bytes(&id.to_le_bytes())?;
    encoder.bytes(&status.to_le_bytes())?;
    encoder.finish()
}

#[derive(Clone, Copy, Default)]
pub struct CaptureMeta {
    pub timestamp_us: u64,
    pub rssi: i8,
    pub wifi_type: u8,
    pub rx_state: u8,
}

pub const STATISTICS_HEADER_LEN: u16 = 112;
pub const STATS_USB_CONNECTED: u32 = 1 << 0;
pub const STATS_BLE_CONNECTED: u32 = 1 << 1;
pub const STATS_BLE_NOTIFY_ENABLED: u32 = 1 << 2;
pub const STATS_BLE_SECURED: u32 = 1 << 3;

/// One-second firmware health snapshot. Rates are normalized to packets/bytes
/// per second even if timer delivery is slightly late. Totals are wrapping u32
/// counters and are intended for diagnostics rather than billing/accounting.
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Statistics {
    pub uptime_ms: u32,
    pub sample_ms: u32,
    pub wifi_rx_pps: u32,
    pub capture_pps: u32,
    pub usb_capture_tx_pps: u32,
    pub ble_capture_tx_pps: u32,
    pub usb_bytes_per_sec: u32,
    pub ble_bytes_per_sec: u32,
    pub ble_notifications_per_sec: u32,
    pub rx_no_buffer_total: u32,
    pub rx_too_large_total: u32,
    pub ble_input_drops_total: u32,
    pub usb_output_drops_total: u32,
    pub ble_output_drops_total: u32,
    pub usb_partial_write_drops_total: u32,
    pub ble_notify_failures_total: u32,
    pub wifi_rx_packets_total: u32,
    pub capture_packets_total: u32,
    pub usb_capture_packets_total: u32,
    pub ble_capture_packets_total: u32,
    pub flags: u32,
    pub usb_queue_depth: u16,
    pub usb_queue_capacity: u16,
    pub ble_queue_depth: u16,
    pub ble_queue_capacity: u16,
    pub ble_mtu: u16,
    pub ble_conn_interval: u16,
    pub ble_conn_latency: u16,
    pub ble_supervision_timeout: u16,
    pub ble_tx_phy: u8,
    pub ble_rx_phy: u8,
}
pub fn is_broadcast(packet: &[u8]) -> bool {
    packet.len() >= 10 && packet[4..10] == [255; 6]
}

pub fn encode_capture(
    out: &mut [u8],
    seq: u32,
    frequency: u16,
    meta: CaptureMeta,
    packet: &[u8],
) -> Result<usize, BufferTooSmall> {
    if packet.len() > MAX_PACKET {
        return Err(BufferTooSmall);
    }
    let mut e = Encoder::new(out)?;
    e.bytes(&header(1, 32))?;
    e.bytes(&(is_broadcast(packet) as u16).to_le_bytes())?;
    e.bytes(&seq.to_le_bytes())?;
    e.bytes(&meta.timestamp_us.to_le_bytes())?;
    e.bytes(&frequency.to_le_bytes())?;
    e.bytes(&(packet.len() as u16).to_le_bytes())?;
    e.bytes(&(packet.len() as u16).to_le_bytes())?;
    e.bytes(&[meta.rssi as u8, meta.wifi_type, meta.rx_state, 0])?;
    e.bytes(packet)?;
    e.finish()
}
pub fn encode_result(
    out: &mut [u8],
    id: u32,
    status: i32,
    len: u16,
    packet: &[u8],
) -> Result<usize, BufferTooSmall> {
    encode_tx_result(out, id, status, len, packet, 0)
}

/// Bit 1 changes only the reply body. The length always describes the request.
pub fn encode_tx_result(
    out: &mut [u8],
    id: u32,
    status: i32,
    len: u16,
    packet: &[u8],
    flags: u16,
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(3, 20))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&status.to_le_bytes())?;
    e.bytes(&len.to_le_bytes())?;
    e.bytes(&[0, 0])?;
    if status == OK {
        if packet.len() != len as usize || packet.len() > MAX_PACKET {
            return Err(BufferTooSmall);
        }
        if flags & TX_COMPACT_RESULT == 0 {
            e.bytes(packet)?;
        }
    }
    e.finish()
}
pub fn encode_enrollment(out: &mut [u8], status: i32) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(5, 16))?;
    e.bytes(&status.to_le_bytes())?;
    e.bytes(&[(status == OK) as u8, 0, 0, 0])?;
    e.finish()
}

pub fn encode_statistics(out: &mut [u8], stats: Statistics) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(6, STATISTICS_HEADER_LEN))?;
    for value in [
        stats.uptime_ms,
        stats.sample_ms,
        stats.wifi_rx_pps,
        stats.capture_pps,
        stats.usb_capture_tx_pps,
        stats.ble_capture_tx_pps,
        stats.usb_bytes_per_sec,
        stats.ble_bytes_per_sec,
        stats.ble_notifications_per_sec,
        stats.rx_no_buffer_total,
        stats.rx_too_large_total,
        stats.ble_input_drops_total,
        stats.usb_output_drops_total,
        stats.ble_output_drops_total,
        stats.usb_partial_write_drops_total,
        stats.ble_notify_failures_total,
        stats.wifi_rx_packets_total,
        stats.capture_packets_total,
        stats.usb_capture_packets_total,
        stats.ble_capture_packets_total,
        stats.flags,
    ] {
        e.bytes(&value.to_le_bytes())?;
    }
    for value in [
        stats.usb_queue_depth,
        stats.usb_queue_capacity,
        stats.ble_queue_depth,
        stats.ble_queue_capacity,
        stats.ble_mtu,
        stats.ble_conn_interval,
        stats.ble_conn_latency,
        stats.ble_supervision_timeout,
    ] {
        e.bytes(&value.to_le_bytes())?;
    }
    e.bytes(&[stats.ble_tx_phy, stats.ble_rx_phy, 0, 0])?;
    e.finish()
}
