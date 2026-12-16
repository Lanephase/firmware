//! Allocation-free, read-only identification of supported ITS facilities
//! message families in captured 802.11 frames.

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(usize)]
pub(super) enum MessageFamily {
    Cam = 0,
    Denm = 1,
    Mapem = 2,
    Spatem = 3,
    Ivim = 4,
    Other = 5,
}

pub(super) const COUNT: usize = 6;

const LLC_SNAP_ITS: [u8; 8] = [0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x89, 0x47];

// Match the app's inline signedData profile. Return only the bounded payload,
// never a trust decision. Encrypted, detached and unknown formats remain Other.
fn inline_data(bytes: &[u8]) -> Option<&[u8]> {
    let encoded = bytes.strip_prefix(&[3, 129, 0, 64, 3, 128])?;
    let (length, rest) = match encoded {
        [size @ 0..=127, rest @ ..] => (usize::from(*size), rest),
        [129, size @ 128..=255, rest @ ..] => (usize::from(*size), rest),
        [130, hi @ 1..=255, lo, rest @ ..] => (usize::from(u16::from_be_bytes([*hi, *lo])), rest),
        _ => return None,
    };
    if rest.len() <= length {
        return None;
    }
    rest.get(..length)
}

/// Unverified receive statistics only. Never used to authorize a message.
pub(super) fn classify(frame: &[u8]) -> MessageFamily {
    if frame.len() < 36 || frame[0] & 0x0f != 8 || frame[1] & 0x40 != 0 {
        return MessageFamily::Other;
    }

    let qos = frame[0] & 0x80 != 0;
    let mac_header: usize = 24
        + if frame[1] & 0x03 == 0x03 { 6 } else { 0 }
        + if qos { 2 } else { 0 }
        + if qos && frame[1] & 0x80 != 0 { 4 } else { 0 };
    let Some(snap_end) = mac_header.checked_add(LLC_SNAP_ITS.len()) else {
        return MessageFamily::Other;
    };
    if frame.len() < snap_end + 4
        || frame.get(mac_header..snap_end) != Some(LLC_SNAP_ITS.as_slice())
    {
        return MessageFamily::Other;
    }

    let payload = &frame[snap_end + 4..];
    let frame = match frame[snap_end] {
        0x11 => payload,
        0x12 => match inline_data(payload) {
            Some(data) => data,
            None => return MessageFamily::Other,
        },
        _ => return MessageFamily::Other,
    };
    let common: usize = 0;
    let Some(common_header) = frame.get(common..common.saturating_add(8)) else {
        return MessageFamily::Other;
    };
    if !matches!(common_header[0] >> 4, 1 | 2) {
        return MessageFamily::Other;
    }

    let extension_len = match common_header[1] {
        0x50 | 0x51 => 28,
        0x20 => 48,
        0x30..=0x32 | 0x40..=0x42 => 44,
        _ => return MessageFamily::Other,
    };
    let Some(btp) = common.checked_add(8 + extension_len) else {
        return MessageFamily::Other;
    };
    let Some(length_end) = common.checked_add(6) else {
        return MessageFamily::Other;
    };
    let Some(length_bytes) = frame.get(common + 4..length_end) else {
        return MessageFamily::Other;
    };
    let btp_length = usize::from(u16::from_be_bytes([length_bytes[0], length_bytes[1]]));
    if btp_length <= 10 || btp.checked_add(btp_length) != Some(frame.len()) {
        return MessageFamily::Other;
    }

    let Some(btp_header_end) = btp.checked_add(4) else {
        return MessageFamily::Other;
    };
    let Some(its_header_end) = btp_header_end.checked_add(6) else {
        return MessageFamily::Other;
    };
    let Some(btp_header) = frame.get(btp..btp_header_end) else {
        return MessageFamily::Other;
    };
    let Some(its_header) = frame.get(btp_header_end..its_header_end) else {
        return MessageFamily::Other;
    };
    let port = u16::from_be_bytes([btp_header[0], btp_header[1]]);
    let version = its_header[0];
    let message_id = its_header[1];

    if !(1..=2).contains(&version) {
        return MessageFamily::Other;
    }
    match (port, message_id) {
        (2001, 2) => MessageFamily::Cam,
        (2002, 1) => MessageFamily::Denm,
        (2003, 5) => MessageFamily::Mapem,
        (2004, 4) => MessageFamily::Spatem,
        (2006, 6) => MessageFamily::Ivim,
        _ => MessageFamily::Other,
    }
}
