//! CTG1 framing, shared unchanged by USB and BLE. No hardware dependencies.
//!
//! Encoding streams header/payload/CRC directly into COBS output. There is no
//! second full-size decoded TX buffer. RX decodes COBS in-place.
pub use crate::config::MAX_PACKET;
// OTA writes must fit even on profiles with smaller capture buffers.
const MAX_UPDATE_DATA: usize = ctg1::MAX_CHUNK;
pub const MAX_DECODED: usize = if 32 + MAX_PACKET < 20 + MAX_UPDATE_DATA {
    20 + MAX_UPDATE_DATA + 4
} else {
    32 + MAX_PACKET + 4
};
pub const MAX_ENCODED: usize = MAX_DECODED + MAX_DECODED / 254 + 2;
pub const TX_SYSTEM_SEQUENCE: u16 = 1;
pub const TX_COMPACT_RESULT: u16 = 2;
pub const TX_REPORT: u16 = 4;
/// This build reports raw driver observations. Qualify the exact board,
/// synthetic MAC configuration and driver ABI on the bench before enabling.
pub const MAC_ACK_QUALIFIED: bool = false;

/// A compact Lab report covers only a signed SHB in the Lab TX frame format,
/// sent between two locally administered unicast addresses.
pub fn tx_report(flags: u16, packet: &[u8]) -> bool {
    flags == (TX_REPORT | TX_COMPACT_RESULT)
        && packet.len() >= frame::LAB_GN_BASIC + 4
        && packet[..2] == [frame::DATA, 0]
        && packet[4..6] == [2, 0]
        && packet[10..12] == [2, 0]
        && packet[4..10] != packet[10..16]
        && packet[frame::LAB_GN_BASIC - 2..frame::LAB_GN_BASIC + 2]
            == [
                frame::LLC_SNAP_ITS[6],
                frame::LLC_SNAP_ITS[7],
                frame::GN_SECURED,
                0,
            ]
}

/// 802.11 and LLC/SNAP facts shared by the wire policy and receive statistics.
pub mod frame {
    /// Frame control byte 0 of a plain (non-QoS) data frame.
    pub const DATA: u8 = 0x08;
    /// LLC/SNAP header carrying EtherType 0x8947 (GeoNetworking).
    pub const LLC_SNAP_ITS: [u8; 8] = [0xaa, 0xaa, 0x03, 0, 0, 0, 0x89, 0x47];
    /// The Lab TX frame: a 24-byte data header, then LLC/SNAP, then the Basic Header.
    pub const LAB_MAC_HEADER: usize = 24;
    pub const LAB_GN_BASIC: usize = LAB_MAC_HEADER + LLC_SNAP_ITS.len();
    /// Basic Header next-header values: Common Header, or a secured packet.
    pub const GN_COMMON: u8 = 0x11;
    pub const GN_SECURED: u8 = 0x12;

    /// Data frame without the protected bit, and with ToDS/FromDS clear.
    pub fn is_lab_data(frame: &[u8]) -> bool {
        frame.len() >= 2 && frame[0] == DATA && frame[1] & 3 == 0
    }

    /// MAC header length of any unprotected 802.11 data frame, including the
    /// four-address, QoS and HT control variants. `None` for other frames.
    pub fn data_header_len(frame: &[u8]) -> Option<usize> {
        if frame.len() < 2 || frame[0] & 0x0f != DATA || frame[1] & 0x40 != 0 {
            return None;
        }
        let qos = frame[0] & 0x80 != 0;
        Some(
            LAB_MAC_HEADER
                + if frame[1] & 0x03 == 0x03 { 6 } else { 0 }
                + if qos { 2 } else { 0 }
                + if qos && frame[1] & 0x80 != 0 { 4 } else { 0 },
        )
    }
}
#[path = "ctg1.rs"]
pub mod ctg1;
pub use ctg1::{INVALID_CRC, INVALID_SIZE, INVALID_STATE, NOT_SUPPORTED, NO_MEM, OK, TIMEOUT};

/// Basic Header in the Lab app's 24-byte 802.11 data + 8-byte LLC/SNAP format.
/// Octets are version/next header, reserved, lifetime, remaining hop limit.
pub fn geonetworking_lifetime_us(packet: &[u8]) -> Option<i64> {
    use frame::*;
    const LIFETIME_BASE_US: [u64; 4] = [50_000, 1_000_000, 10_000_000, 100_000_000];

    if packet.len() < LAB_GN_BASIC + 4
        || !is_lab_data(packet)
        || packet[LAB_MAC_HEADER..LAB_GN_BASIC] != LLC_SNAP_ITS
        || !matches!(packet[LAB_GN_BASIC], GN_COMMON | GN_SECURED)
    {
        return None;
    }
    let encoded = packet[LAB_GN_BASIC + 2];
    let multiplier = u64::from(encoded >> 2);
    let base = usize::from(encoded & 3);
    Some((multiplier * LIFETIME_BASE_US[base]) as i64)
}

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
    Discover {
        id: u32,
    },
    Identity {
        id: u32,
    },
    Enroll,
    UsbAccess(&'a [u8]),
    UsbLogRead(&'a [u8]),
    Update {
        id: u32,
        operation: u8,
        value: u32,
        data: &'a [u8],
    },
    CbrSample {
        sequence: u32,
        busy_us: u32,
    },
    DccDiagnostics {
        id: u32,
        major: u16,
        minor: u16,
    },
    License {
        id: u32,
        op: u8,
        payload: &'a [u8],
    },
    Ignore,
}

pub fn parse_record(decoded: &[u8], from_usb: bool) -> Request<'_> {
    parse_record_for_profile(
        decoded,
        from_usb,
        crate::config::LAB_DCC && !crate::config::DCC_CCA_CALIBRATED,
    )
}

fn parse_record_for_profile(
    decoded: &[u8],
    from_usb: bool,
    external_cbr_enabled: bool,
) -> Request<'_> {
    let n = decoded.len();
    if n < 12 || &decoded[..4] != b"CTG1" || decoded[4] != ctg1::FRAME {
        return Request::Ignore;
    }
    let header = u16_at(decoded, 6) as usize;
    let tx = decoded[5] == ctg1::SUBMIT && header == ctg1::SUBMIT_HEADER as usize && n >= 20;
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
    if decoded[5] == 22 {
        return if from_usb && header == 8 && n == 197 && decoded[8] == 1 && decoded[9] <= 5 {
            Request::UsbAccess(&decoded[8..193])
        } else {
            Request::Ignore
        };
    }
    // Optional logger transport. Only the BLE owner can mint a file grant.
    if decoded[5] == 20 {
        return if from_usb && header == 32 && n == 36 {
            Request::UsbLogRead(&decoded[8..32])
        } else {
            Request::Ignore
        };
    }
    if decoded[5] == ctg1::ENROLL {
        return if from_usb
            && header == ctg1::ENROLL_HEADER as usize
            && n == header + 4
            && decoded[8] == 1
        {
            Request::Enroll
        } else {
            Request::Ignore
        };
    }
    if decoded[5] == ctg1::DCC_SAMPLE {
        if !external_cbr_enabled
            || !from_usb
            || header != ctg1::DCC_SAMPLE_HEADER as usize
            || n != header + 4
        {
            return Request::Ignore;
        }
        let busy_us = u32_at(decoded, 12);
        if busy_us > ctg1::DCC_WINDOW_US {
            return Request::Ignore;
        }
        return Request::CbrSample {
            sequence: u32_at(decoded, 8),
            busy_us,
        };
    }
    if decoded[5] == ctg1::DCC_REQUEST {
        if header != ctg1::DCC_REQUEST_HEADER as usize || n != header + 4 {
            return Request::Ignore;
        }
        return Request::DccDiagnostics {
            id: u32_at(decoded, 8),
            major: u16_at(decoded, 12),
            minor: u16_at(decoded, 14),
        };
    }
    if decoded[5] == ctg1::CREDENTIAL {
        if from_usb
            || header != ctg1::CREDENTIAL_HEADER as usize
            || n < header + 4
            || decoded[13..16] != [1, 0, 0]
        {
            return Request::Ignore;
        }
        let op = decoded[12];
        let sizes = ctg1::CREDENTIAL_LENGTHS;
        if sizes.get(usize::from(op)) != Some(&(n - header - 4)) {
            return Request::Ignore;
        }
        return Request::Credentials {
            id: u32_at(decoded, 8),
            op,
            payload: &decoded[header..n - 4],
        };
    }
    if decoded[5] == ctg1::LICENSE {
        // USB is allowed: an install is authorised by the issuer's signature.
        // The C boundary enforces session, owner and provisioning rules.
        if header != ctg1::LICENSE_HEADER as usize || n < header + 4 || decoded[13..16] != [1, 0, 0]
        {
            return Request::Ignore;
        }
        let op = usize::from(decoded[12]);
        let size = n - header - 4;
        match (
            ctg1::LICENSE_MIN_LENGTHS.get(op),
            ctg1::LICENSE_MAX_LENGTHS.get(op),
        ) {
            (Some(&low), Some(&high)) if (low..=high).contains(&size) => {}
            _ => return Request::Ignore,
        }
        return Request::License {
            id: u32_at(decoded, 8),
            op: decoded[12],
            payload: &decoded[header..n - 4],
        };
    }
    if decoded[5] == ctg1::DISCOVER && header == ctg1::DISCOVER_HEADER as usize && n == header + 4 {
        return Request::Discover {
            id: u32_at(decoded, 8),
        };
    }
    if decoded[5] == ctg1::IDENTITY && header == ctg1::IDENTITY_HEADER as usize && n == 16 {
        return Request::Identity {
            id: u32_at(decoded, 8),
        };
    }
    if decoded[5] == ctg1::UPDATE {
        if header != ctg1::UPDATE_HEADER as usize || n < header + 4 || decoded[13..16] != [0; 3] {
            return Request::Ignore;
        }
        let data = &decoded[header..n - 4];
        let operation = decoded[12];
        if (operation == ctg1::UPDATE_OP_WRITE && !data.is_empty() && data.len() <= MAX_UPDATE_DATA)
            || (matches!(
                operation,
                ctg1::UPDATE_OP_BEGIN | ctg1::UPDATE_OP_FINISH | ctg1::UPDATE_OP_CANCEL
            ) && data.is_empty())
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
    if u16_at(decoded, 14) & TX_REPORT != 0
        && (!crate::config::LAB_DCC || !tx_report(u16_at(decoded, 14), &decoded[16..16 + len]))
    {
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
    [
        b'C',
        b'T',
        b'G',
        b'1',
        ctg1::FRAME,
        kind,
        len as u8,
        (len >> 8) as u8,
    ]
}

/// Runtime facts, independent of any client and of the marketing version.
#[derive(Clone, Copy, Default)]
pub struct Discovery {
    pub profile: u8,
    pub slot: u32,
    pub display: bool,
    pub certificates: bool,
    pub authenticated: bool,
    pub busy: bool,
    pub license: bool,
}

pub fn encode_capabilities(
    out: &mut [u8],
    id: u32,
    facts: Discovery,
) -> Result<usize, BufferTooSmall> {
    encode_radio_capabilities(out, id, facts, true)
}

pub fn encode_radio_capabilities(
    out: &mut [u8],
    id: u32,
    facts: Discovery,
    radio: bool,
) -> Result<usize, BufferTooSmall> {
    use ctg1::*;
    let mut compiled = FEATURE_CAPTURE | FEATURE_STATISTICS;
    if !crate::config::RX_ONLY {
        compiled |= FEATURE_LAB;
    }
    if crate::config::LAB_DCC && !crate::config::RX_ONLY {
        compiled |= FEATURE_DCC_DIAGNOSTICS;
        if facts.profile == PROFILE_SIGNED_OPEN {
            compiled |= FEATURE_TX_REPORT;
            if MAC_ACK_QUALIFIED {
                compiled |= FEATURE_MAC_ACK;
            }
        }
    }
    if facts.display {
        compiled |= FEATURE_DISPLAY;
    }
    // Set only when an issuer key is provisioned. It identifies no purchase:
    // clients verify the signed record and the device proof themselves.
    if facts.license {
        compiled |= FEATURE_LICENSE;
    }
    if facts.certificates && facts.profile == PROFILE_DEVELOPMENT {
        compiled |= FEATURE_CERTIFICATES;
    }
    let layout = match facts.slot {
        SLOT_4 => LAYOUT_4,
        SLOT_8 => LAYOUT_8,
        SLOT_16 => LAYOUT_16,
        _ => 0,
    };
    if matches!(facts.profile, PROFILE_SIGNED_OPEN | PROFILE_SECURE_BOOT) && layout != 0 {
        compiled |= FEATURE_OTA;
    }
    let mut allowed = compiled;
    if !radio {
        allowed &= !(FEATURE_CAPTURE
            | FEATURE_LAB
            | FEATURE_DCC_DIAGNOSTICS
            | FEATURE_TX_REPORT
            | FEATURE_MAC_ACK);
    }
    if !facts.authenticated {
        allowed &= !FEATURE_CERTIFICATES;
    }
    if facts.busy {
        allowed &= !FEATURE_LICENSE;
    }
    if facts.busy || layout == 0 {
        allowed &= !(FEATURE_LAB
            | FEATURE_CERTIFICATES
            | FEATURE_OTA
            | FEATURE_TX_REPORT
            | FEATURE_MAC_ACK);
    }
    let mut bytes = [0u8; CAPABILITIES_HEADER as usize];
    bytes[..8].copy_from_slice(&header(CAPABILITIES, CAPABILITIES_HEADER));
    bytes[8..12].copy_from_slice(&id.to_le_bytes());
    macro_rules! field {
        ($offset:expr,$value:expr) => {{
            let data = ($value).to_le_bytes();
            bytes[$offset..$offset + data.len()].copy_from_slice(&data);
        }};
    }
    field!(OFFSET_MAJOR, MAJOR);
    field!(OFFSET_MINOR, MINOR);
    field!(OFFSET_COMPILED, compiled);
    field!(OFFSET_ALLOWED, allowed);
    field!(OFFSET_PACKET, MAX_PACKET as u16);
    if compiled & FEATURE_OTA != 0 {
        field!(OFFSET_CHUNK, MAX_CHUNK as u16);
    }
    field!(OFFSET_SLOT, facts.slot);
    field!(OFFSET_LAYOUT, layout);
    bytes[OFFSET_PROFILE] = facts.profile;
    let mut e = Encoder::new(out)?;
    e.bytes(&bytes)?;
    e.finish()
}

pub fn encode_usb_log(
    out: &mut [u8],
    id: u32,
    offset: u32,
    body: &[u8],
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(21, 16))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&offset.to_le_bytes())?;
    e.bytes(body)?;
    e.finish()
}

/// Read-only USB presence. No request ID, authorization, or pairing state.
pub fn encode_usb_presence(
    out: &mut [u8],
    suffix: [u8; 2],
    profile: u8,
    version: &[u8; 32],
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(24, 48))?;
    e.bytes(&[1, suffix[0], suffix[1], 0, profile, 0, 0, 0])?;
    e.bytes(version)?;
    e.finish()
}

pub fn encode_usb_access(out: &mut [u8], reply: &[u8; 84]) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(23, 8))?;
    e.bytes(reply)?;
    e.finish()
}

pub fn encode_credentials(
    out: &mut [u8],
    id: u32,
    op: u8,
    status: u8,
    body: &[u8; 196],
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::CREDENTIALS, ctg1::CREDENTIALS_HEADER))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&[op, 1, status, 0])?;
    e.bytes(body)?;
    e.finish()
}

pub fn encode_license(
    out: &mut [u8],
    id: u32,
    op: u8,
    status: u8,
    body: &[u8; ctg1::LICENSE_REPLY],
) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::LICENSED, ctg1::LICENSED_HEADER))?;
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
    encoder.bytes(&header(ctg1::IDENTIFIED, ctg1::IDENTIFIED_HEADER))?;
    encoder.bytes(&id.to_le_bytes())?;
    encoder.bytes(&[profile, 0, 0, 0])?;
    encoder.bytes(version)?;
    encoder.finish()
}

pub fn encode_update_result(out: &mut [u8], id: u32, status: i32) -> Result<usize, BufferTooSmall> {
    let mut encoder = Encoder::new(out)?;
    encoder.bytes(&header(ctg1::UPDATED, ctg1::UPDATED_HEADER))?;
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

pub const STATISTICS_HEADER_LEN: u16 = ctg1::STATISTICS_HEADER;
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
    e.bytes(&header(ctg1::CAPTURE, ctg1::CAPTURE_HEADER))?;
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
    encode_tx_report(out, id, status, len, packet, flags, 0)
}

/// Bytes 18..19 stay zero for legacy requests and rejected submissions.
/// Low byte: 1 unknown, 2/3 driver success/failure, 4/5 qualified ACK/no ACK.
/// High byte: elapsed milliseconds (saturating).
pub fn encode_tx_report(
    out: &mut [u8],
    id: u32,
    status: i32,
    len: u16,
    packet: &[u8],
    flags: u16,
    observation: u16,
) -> Result<usize, BufferTooSmall> {
    let report = if status == OK && crate::config::LAB_DCC && tx_report(flags, packet) {
        let raw = observation as u8;
        let kind = match raw {
            2 | 3 if MAC_ACK_QUALIFIED => raw + 2,
            2 | 3 => raw,
            _ => 1,
        };
        (observation & 0xff00) | u16::from(kind)
    } else {
        0
    };
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::RESULT, ctg1::RESULT_HEADER))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&status.to_le_bytes())?;
    e.bytes(&len.to_le_bytes())?;
    e.bytes(&report.to_le_bytes())?;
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
    e.bytes(&header(ctg1::ENROLLED, ctg1::ENROLLED_HEADER))?;
    e.bytes(&status.to_le_bytes())?;
    e.bytes(&[(status == OK) as u8, 0, 0, 0])?;
    e.finish()
}

pub fn encode_boot_fault(out: &mut [u8], words: [u32; 8]) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::BOOT_FAULT, ctg1::BOOT_FAULT_HEADER))?;
    for word in words {
        e.bytes(&word.to_le_bytes())?;
    }
    e.finish()
}

pub fn encode_statistics(out: &mut [u8], stats: Statistics) -> Result<usize, BufferTooSmall> {
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::STATISTICS, STATISTICS_HEADER_LEN))?;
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

/// A point-in-time Lab DCC snapshot. Missing measurements use the generated
/// unavailable sentinel, keeping an idle 0 μs window distinct from no sample.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DccSnapshot {
    pub uptime_ms: u32,
    pub source: u8,
    pub validity: u8,
    pub fallback_reason: u8,
    pub last_sample_result: u8,
    pub sample_sequence: u32,
    pub sample_age_us: u32,
    pub window_us: u32,
    pub busy_us: u32,
    pub filtered_cbr_ppm: u32,
    pub controller_duty_ppm: u32,
    pub gate_remaining_us: u32,
    pub estimated_airtime_us: u32,
    pub radio_queue_depth: u16,
    pub radio_queue_capacity: u16,
    pub radio_queue_high_water: u16,
    pub admissions: u32,
    pub deferrals: u32,
    pub timeouts: u32,
    pub driver_failures: u32,
    pub rejected_samples: u32,
    pub measurement_flags: u32,
}

impl DccSnapshot {
    pub const fn unavailable() -> Self {
        Self {
            uptime_ms: 0,
            source: ctg1::DCC_SOURCE_UNAVAILABLE as u8,
            validity: ctg1::DCC_VALIDITY_UNAVAILABLE as u8,
            fallback_reason: ctg1::DCC_FALLBACK_NO_SAMPLE as u8,
            last_sample_result: ctg1::DCC_SAMPLE_RESULT_NONE as u8,
            sample_sequence: ctg1::DCC_SENTINEL_UNAVAILABLE_U32,
            sample_age_us: ctg1::DCC_SENTINEL_UNAVAILABLE_U32,
            window_us: ctg1::DCC_WINDOW_US,
            busy_us: ctg1::DCC_SENTINEL_UNAVAILABLE_U32,
            filtered_cbr_ppm: ctg1::DCC_SENTINEL_UNAVAILABLE_U32,
            controller_duty_ppm: 0,
            gate_remaining_us: 0,
            estimated_airtime_us: 0,
            radio_queue_depth: 0,
            radio_queue_capacity: 0,
            radio_queue_high_water: 0,
            admissions: 0,
            deferrals: 0,
            timeouts: 0,
            driver_failures: 0,
            rejected_samples: 0,
            measurement_flags: 0,
        }
    }
}

/// Encode a same-transport CTG1 DCC response. This request is a pure read and
/// carries its own fixed-size, versioned snapshot contract.
pub fn encode_dcc_snapshot(
    out: &mut [u8],
    id: u32,
    requested_major: u16,
    requested_minor: u16,
    snapshot: DccSnapshot,
) -> Result<usize, BufferTooSmall> {
    let supported = requested_major == ctg1::DCC_MAJOR && requested_minor == ctg1::DCC_MINOR;
    let snapshot = if supported {
        snapshot
    } else {
        DccSnapshot::unavailable()
    };
    let status = if supported {
        ctg1::DCC_STATUS_OK as u8
    } else {
        ctg1::DCC_STATUS_UNSUPPORTED_VERSION as u8
    };
    let mut e = Encoder::new(out)?;
    e.bytes(&header(ctg1::DCC_SNAPSHOT, ctg1::DCC_SNAPSHOT_HEADER))?;
    e.bytes(&id.to_le_bytes())?;
    e.bytes(&ctg1::DCC_MAJOR.to_le_bytes())?;
    e.bytes(&ctg1::DCC_MINOR.to_le_bytes())?;
    e.bytes(&ctg1::DCC_SNAPSHOT_LENGTH.to_le_bytes())?;
    e.bytes(&[status, 0])?;
    e.bytes(&snapshot.uptime_ms.to_le_bytes())?;
    e.bytes(&[
        snapshot.source,
        snapshot.validity,
        snapshot.fallback_reason,
        snapshot.last_sample_result,
    ])?;
    e.bytes(&snapshot.sample_sequence.to_le_bytes())?;
    e.bytes(&snapshot.sample_age_us.to_le_bytes())?;
    e.bytes(&snapshot.window_us.to_le_bytes())?;
    e.bytes(&snapshot.busy_us.to_le_bytes())?;
    e.bytes(&snapshot.filtered_cbr_ppm.to_le_bytes())?;
    e.bytes(&snapshot.controller_duty_ppm.to_le_bytes())?;
    e.bytes(&snapshot.gate_remaining_us.to_le_bytes())?;
    e.bytes(&snapshot.estimated_airtime_us.to_le_bytes())?;
    e.bytes(&snapshot.radio_queue_depth.to_le_bytes())?;
    e.bytes(&snapshot.radio_queue_capacity.to_le_bytes())?;
    e.bytes(&snapshot.radio_queue_high_water.to_le_bytes())?;
    e.bytes(&0u16.to_le_bytes())?;
    e.bytes(&snapshot.admissions.to_le_bytes())?;
    e.bytes(&snapshot.deferrals.to_le_bytes())?;
    e.bytes(&snapshot.timeouts.to_le_bytes())?;
    e.bytes(&snapshot.driver_failures.to_le_bytes())?;
    e.bytes(&snapshot.rejected_samples.to_le_bytes())?;
    e.bytes(&snapshot.measurement_flags.to_le_bytes())?;
    e.finish()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cbr_record(sequence: u32, busy_us: u32) -> Vec<u8> {
        let mut bytes = Vec::from(header(ctg1::DCC_SAMPLE, ctg1::DCC_SAMPLE_HEADER));
        bytes.extend_from_slice(&sequence.to_le_bytes());
        bytes.extend_from_slice(&busy_us.to_le_bytes());
        bytes.extend_from_slice(&crc32(&bytes).to_le_bytes());
        bytes
    }

    #[test]
    fn external_cbr_requires_lab_usb_and_a_bounded_window() {
        let bytes = cbr_record(7, 62_500);
        assert_eq!(
            parse_record_for_profile(&bytes, true, true),
            Request::CbrSample {
                sequence: 7,
                busy_us: 62_500,
            }
        );
        assert_eq!(
            parse_record_for_profile(&bytes, false, true),
            Request::Ignore
        );
        assert_eq!(
            parse_record_for_profile(&bytes, true, false),
            Request::Ignore
        );

        assert_eq!(
            parse_record_for_profile(&cbr_record(8, 100_001), true, true),
            Request::Ignore
        );
        let mut malformed = cbr_record(9, 1);
        malformed[6] = 15;
        let checksum = crc32(&malformed[..malformed.len() - 4]);
        let end = malformed.len();
        malformed[end - 4..].copy_from_slice(&checksum.to_le_bytes());
        assert_eq!(
            parse_record_for_profile(&malformed, true, true),
            Request::Ignore
        );
        let mut bad_crc = cbr_record(10, 1);
        bad_crc[12] ^= 1;
        assert_eq!(
            parse_record_for_profile(&bad_crc, true, true),
            Request::Ignore
        );
    }
}
