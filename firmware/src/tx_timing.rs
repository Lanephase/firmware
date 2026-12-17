use crate::protocol as wire;

// This local residence limit starts at the first CTG1 fragment. TS 103 900
// 6.1.5 and TS 103 300-3 6.4.4 measure generation at the host facilities
// layer. CTG1 has no originating trigger, position clock or expiry metadata.
// USB/BLE input and radio queue delay must not be confused with those clocks.
const MAX_RESIDENCE_US: i64 = 1_000_000;
#[derive(Default)]
pub(crate) struct RecordClock(Option<i64>);
impl RecordClock {
    pub(crate) fn observe(&mut self, byte: u8, received_us: i64) -> Option<i64> {
        if byte == 0 {
            self.0.take().map(|t| t.saturating_add(MAX_RESIDENCE_US))
        } else {
            self.0.get_or_insert(received_us);
            None
        }
    }
}

pub(crate) fn bounded_tx_deadline_us(record_expiry_us: i64, packet: &[u8], lab: bool) -> i64 {
    if !lab {
        return record_expiry_us;
    }
    let Some(lifetime_us) = wire::geonetworking_lifetime_us(packet) else {
        return record_expiry_us;
    };
    let started_us = record_expiry_us.saturating_sub(MAX_RESIDENCE_US);
    record_expiry_us.min(started_us.saturating_add(lifetime_us))
}
