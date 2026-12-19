//! Bounded adaptive DCC gate for the Lab radio worker.
//!
//! The CBR input is a measured busy-time value for the immediately preceding
//! 100 ms window. Missing measurements select the most restrictive δ value.

pub const WINDOW_US: i64 = crate::protocol::ctg1::DCC_WINDOW_US as i64;
const MAX_SAMPLE_AGE_US: i64 = WINDOW_US;
const MIN_SAMPLE_SPACING_US: i64 = 80_000;
const MAX_SAMPLE_SPACING_US: i64 = 120_000;
const UPDATE_INTERVAL_US: i64 = 200_000;
const PREVIOUS_SAMPLE_MAX_AGE_US: i64 = 2 * WINDOW_US;

const Q: i64 = 1_000_000_000;
const ALPHA: i64 = 16_000_000;
const ONE_MINUS_ALPHA: i64 = Q - ALPHA;
const BETA: i64 = 1_200_000;
const CBR_TARGET: i64 = 680_000_000;
const DELTA_MIN: i64 = 600_000;
const DELTA_MAX: i64 = 30_000_000;
const G_PLUS_MAX: i64 = 500_000;
const G_MINUS_MAX: i64 = -250_000;

const MIN_GATE_INTERVAL_US: i64 = 25_000;
const MAX_GATE_INTERVAL_US: i64 = 1_000_000;
const DEFER_STATUS_BASE: u32 = 0x0DCC_0000;

#[derive(Clone, Copy)]
struct Sample {
    busy_us: u32,
    end_us: i64,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct GateSnapshot {
    pub source: u8,
    pub latest_sequence: Option<u32>,
    pub latest_end_us: Option<i64>,
    pub latest_busy_us: Option<u32>,
    pub previous_end_us: Option<i64>,
    pub latest_gap: bool,
    pub filtered_cbr_valid: bool,
    pub filtered_cbr_ppm: u32,
    pub controller_duty_ppm: u32,
    pub gate_open_us: Option<i64>,
    pub estimated_airtime_us: u32,
    pub last_sample_result: u8,
    pub rejected_samples: u32,
}

/// Adaptive δ controller and Annex B gate state. Only the radio worker calls
/// `admit`, while USB or calibrated CCA sample input may call `accept_sample`.
pub struct Gate {
    last_sequence: Option<u32>,
    previous: Option<Sample>,
    latest: Option<Sample>,
    cbr_its: i64,
    delta: i64,
    next_update_us: i64,
    gate_closed_us: Option<i64>,
    gate_open_us: Option<i64>,
    closed_airtime_us: u32,
    source: u8,
    latest_gap: bool,
    filtered_cbr_valid: bool,
    last_sample_result: u8,
    rejected_samples: u32,
}

impl Gate {
    pub const fn new() -> Self {
        Self {
            last_sequence: None,
            previous: None,
            latest: None,
            cbr_its: 0,
            delta: DELTA_MIN,
            next_update_us: UPDATE_INTERVAL_US,
            gate_closed_us: None,
            gate_open_us: None,
            closed_airtime_us: 0,
            source: crate::protocol::ctg1::DCC_SOURCE_UNAVAILABLE as u8,
            latest_gap: false,
            filtered_cbr_valid: false,
            last_sample_result: crate::protocol::ctg1::DCC_SAMPLE_RESULT_NONE as u8,
            rejected_samples: 0,
        }
    }

    /// Accept one 100 ms busy-time sample. Sequence numbers must advance in
    /// modulo-2^32 order, and the window end must be fresh in the firmware clock.
    pub fn accept_sample(
        &mut self,
        sequence: u32,
        busy_us: u32,
        sample_end_us: i64,
        now_us: i64,
    ) -> bool {
        self.accept_sample_from(
            sequence,
            busy_us,
            sample_end_us,
            now_us,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        )
    }

    /// Accept a sample from the selected, explicitly identified measurement source.
    pub fn accept_sample_from(
        &mut self,
        sequence: u32,
        busy_us: u32,
        sample_end_us: i64,
        now_us: i64,
        source: u8,
    ) -> bool {
        if busy_us > WINDOW_US as u32 || sample_end_us < 0 || sample_end_us > now_us {
            return self.reject_sample(crate::protocol::ctg1::DCC_SAMPLE_RESULT_INVALID as u8);
        }
        if now_us.saturating_sub(sample_end_us) > MAX_SAMPLE_AGE_US {
            return self.reject_sample(crate::protocol::ctg1::DCC_SAMPLE_RESULT_STALE as u8);
        }
        let mut consecutive = self.last_sequence.is_none();
        if let Some(previous_sequence) = self.last_sequence {
            let advance = sequence.wrapping_sub(previous_sequence);
            if advance == 0 || advance >= 0x8000_0000 {
                return self
                    .reject_sample(crate::protocol::ctg1::DCC_SAMPLE_RESULT_OUT_OF_ORDER as u8);
            }
            consecutive = advance == 1;
        }
        let mut paired_previous = self.latest;
        if let Some(latest) = self.latest {
            let spacing = sample_end_us.saturating_sub(latest.end_us);
            if spacing < MIN_SAMPLE_SPACING_US {
                return self.reject_sample(crate::protocol::ctg1::DCC_SAMPLE_RESULT_TOO_SOON as u8);
            }
            self.latest_gap = !consecutive || spacing > MAX_SAMPLE_SPACING_US;
            if !consecutive || spacing > MAX_SAMPLE_SPACING_US {
                paired_previous = None;
            }
        } else {
            paired_previous = None;
            self.latest_gap = false;
        }

        self.previous = paired_previous;
        self.latest = Some(Sample {
            busy_us,
            end_us: sample_end_us,
        });
        self.last_sequence = Some(sequence);
        self.source = source;
        self.last_sample_result = crate::protocol::ctg1::DCC_SAMPLE_RESULT_ACCEPTED as u8;
        self.update_if_due(now_us);
        true
    }

    fn reject_sample(&mut self, result: u8) -> bool {
        self.last_sample_result = result;
        self.rejected_samples = self.rejected_samples.wrapping_add(1);
        false
    }

    /// Return zero when this packet may cross the gate. Otherwise return the
    /// status word `0x0DCC0000 | wait_ms`, with wait_ms in 1..=1000.
    pub fn admit(&mut self, packet_len: u32, now_us: i64) -> u32 {
        self.restrict_if_samples_missing(now_us);
        self.update_if_due(now_us);
        self.restrict_if_samples_missing(now_us);

        if let Some(gate_open_us) = self.gate_open_us {
            if now_us < gate_open_us {
                let wait_us = gate_open_us.saturating_sub(now_us);
                let wait_ms = wait_us
                    .saturating_add(999)
                    .checked_div(1_000)
                    .unwrap_or(1)
                    .clamp(1, 1_000) as u32;
                return DEFER_STATUS_BASE | wait_ms;
            }
        }

        let airtime_us = estimate_airtime_us(packet_len);
        let interval_us = gate_interval_us(airtime_us, self.delta);
        self.gate_closed_us = Some(now_us);
        self.gate_open_us = Some(now_us.saturating_add(interval_us));
        self.closed_airtime_us = airtime_us;
        0
    }

    #[cfg(test)]
    fn delta(&self) -> i64 {
        self.delta
    }

    #[cfg(test)]
    fn gate_open_us(&self) -> Option<i64> {
        self.gate_open_us
    }

    pub fn snapshot(&self) -> GateSnapshot {
        GateSnapshot {
            source: self.source,
            latest_sequence: self.latest.map(|_| self.last_sequence.unwrap_or(0)),
            latest_end_us: self.latest.map(|sample| sample.end_us),
            latest_busy_us: self.latest.map(|sample| sample.busy_us),
            previous_end_us: self.previous.map(|sample| sample.end_us),
            latest_gap: self.latest_gap,
            filtered_cbr_valid: self.filtered_cbr_valid,
            filtered_cbr_ppm: ((self.cbr_its * 1_000_000) / Q).clamp(0, 1_000_000) as u32,
            controller_duty_ppm: ((self.delta * 1_000_000) / Q).clamp(0, 1_000_000) as u32,
            gate_open_us: self.gate_open_us,
            estimated_airtime_us: self.closed_airtime_us,
            last_sample_result: self.last_sample_result,
            rejected_samples: self.rejected_samples,
        }
    }

    fn has_fresh_pair(&self, now_us: i64) -> bool {
        let (Some(previous), Some(latest)) = (self.previous, self.latest) else {
            return false;
        };
        let latest_age = now_us.saturating_sub(latest.end_us);
        let previous_age = now_us.saturating_sub(previous.end_us);
        (0..=MAX_SAMPLE_AGE_US).contains(&latest_age)
            && (0..=PREVIOUS_SAMPLE_MAX_AGE_US).contains(&previous_age)
    }

    fn restrict_if_samples_missing(&mut self, now_us: i64) {
        if !self.has_fresh_pair(now_us) {
            self.set_delta(DELTA_MIN, now_us);
        }
    }

    fn update_if_due(&mut self, now_us: i64) {
        if now_us < self.next_update_us {
            return;
        }
        let next_period = now_us.div_euclid(UPDATE_INTERVAL_US).saturating_add(1);
        self.next_update_us = next_period.saturating_mul(UPDATE_INTERVAL_US);
        if !self.has_fresh_pair(now_us) {
            self.set_delta(DELTA_MIN, now_us);
            return;
        }

        let previous = self.previous.expect("fresh sample pair");
        let latest = self.latest.expect("fresh sample pair");
        let previous_cbr = i64::from(previous.busy_us) * Q / WINDOW_US;
        let latest_cbr = i64::from(latest.busy_us) * Q / WINDOW_US;
        let measured_pair = (previous_cbr + latest_cbr) / 2;
        self.cbr_its = (self.cbr_its + measured_pair) / 2;
        self.filtered_cbr_valid = true;

        let difference = CBR_TARGET - self.cbr_its;
        let offset = if difference > 0 {
            (BETA * difference / Q).min(G_PLUS_MAX)
        } else {
            (BETA * difference / Q).max(G_MINUS_MAX)
        };
        let next_delta = (ONE_MINUS_ALPHA * self.delta / Q + offset).clamp(DELTA_MIN, DELTA_MAX);
        self.set_delta(next_delta, now_us);
    }

    fn set_delta(&mut self, delta: i64, now_us: i64) {
        let delta = delta.clamp(DELTA_MIN, DELTA_MAX);
        if delta == self.delta {
            return;
        }
        let (Some(gate_closed_us), Some(gate_open_us)) = (self.gate_closed_us, self.gate_open_us)
        else {
            self.delta = delta;
            return;
        };
        if now_us >= gate_open_us {
            self.delta = delta;
            return;
        }

        let old_span_us = gate_open_us.saturating_sub(gate_closed_us).max(1);
        let remaining_us = gate_open_us.saturating_sub(now_us).max(0);
        let elapsed_us = now_us.saturating_sub(gate_closed_us).max(0);
        let target_span_us = ratio_ceil(
            u64::from(self.closed_airtime_us).saturating_mul(Q as u64),
            delta as u64,
        ) as i64;
        let updated_span_us = target_span_us
            .saturating_mul(remaining_us)
            .checked_div(old_span_us)
            .unwrap_or(0)
            .saturating_add(elapsed_us)
            .clamp(MIN_GATE_INTERVAL_US, MAX_GATE_INTERVAL_US);

        self.delta = delta;
        self.gate_open_us = Some(gate_closed_us.saturating_add(updated_span_us));
    }
}

impl Default for Gate {
    fn default() -> Self {
        Self::new()
    }
}

fn ratio_ceil(numerator: u64, denominator: u64) -> u64 {
    numerator
        .saturating_add(denominator.saturating_sub(1))
        .checked_div(denominator.max(1))
        .unwrap_or(0)
}

/// Conservative 10 MHz, 6 Mbps OFDM estimate including service, tail,
/// symbol padding and the preamble/signal field.
pub fn estimate_airtime_us(packet_len: u32) -> u32 {
    let data_bits = 16u64 + u64::from(packet_len.saturating_add(4)) * 8 + 6;
    let symbols = data_bits.saturating_add(47) / 48;
    (40 + symbols.saturating_mul(8)).min(u64::from(u32::MAX)) as u32
}

fn gate_interval_us(airtime_us: u32, delta: i64) -> i64 {
    let numerator = u64::from(airtime_us).saturating_mul(Q as u64);
    (ratio_ceil(numerator, delta as u64).min(MAX_GATE_INTERVAL_US as u64) as i64)
        .max(MIN_GATE_INTERVAL_US)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_bad_stale_and_out_of_order_samples() {
        let mut gate = Gate::new();
        assert!(!gate.accept_sample(1, 100_001, 100_000, 100_000));
        assert!(!gate.accept_sample(1, 50_000, 110_000, 100_000));
        assert!(!gate.accept_sample(1, 50_000, 0, 100_001));

        assert!(gate.accept_sample(u32::MAX, 50_000, 100_000, 100_000));
        assert!(gate.accept_sample(0, 60_000, 200_000, 200_000));
        assert!(!gate.accept_sample(0, 60_000, 300_000, 300_000));
        assert!(!gate.accept_sample(u32::MAX, 60_000, 300_000, 300_000));
        assert!(!gate.accept_sample(1, 60_000, 220_000, 300_000));

        let mut stale = Gate::new();
        assert!(!stale.accept_sample(1, 10_000, 100_000, 200_001));
    }

    #[test]
    fn sequence_gaps_and_non_nominal_spacing_break_the_cbr_pair() {
        let mut gate = Gate::new();
        assert!(gate.accept_sample(5, 10_000, 100_000, 100_000));
        assert!(gate.accept_sample(7, 20_000, 200_000, 200_000));
        assert!(!gate.has_fresh_pair(200_000));
        assert_eq!(gate.delta(), DELTA_MIN);
        assert!(gate.accept_sample(8, 30_000, 300_000, 300_000));
        assert!(gate.has_fresh_pair(300_000));

        let mut spacing = Gate::new();
        assert!(spacing.accept_sample(1, 10_000, 100_000, 100_000));
        assert!(spacing.accept_sample(2, 20_000, 221_000, 221_000));
        assert!(!spacing.has_fresh_pair(221_000));
    }

    #[test]
    fn telemetry_distinguishes_idle_missing_stale_out_of_order_and_gapped_samples() {
        let mut gate = Gate::new();
        let empty = gate.snapshot();
        assert_eq!(
            empty.source,
            crate::protocol::ctg1::DCC_SOURCE_UNAVAILABLE as u8
        );
        assert_eq!(empty.latest_busy_us, None);

        assert!(gate.accept_sample_from(
            7,
            0,
            100_000,
            100_000,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        ));
        let idle = gate.snapshot();
        assert_eq!(idle.latest_busy_us, Some(0));
        assert_eq!(
            idle.last_sample_result,
            crate::protocol::ctg1::DCC_SAMPLE_RESULT_ACCEPTED as u8
        );
        assert_eq!(
            idle.source,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8
        );
        assert!(!gate.accept_sample_from(
            6,
            1,
            101_000,
            101_000,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        ));
        assert_eq!(
            gate.snapshot().last_sample_result,
            crate::protocol::ctg1::DCC_SAMPLE_RESULT_OUT_OF_ORDER as u8
        );
        assert!(!gate.accept_sample_from(
            8,
            1,
            179_999,
            179_999,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        ));
        assert_eq!(
            gate.snapshot().last_sample_result,
            crate::protocol::ctg1::DCC_SAMPLE_RESULT_TOO_SOON as u8
        );
        assert!(!gate.accept_sample_from(
            8,
            1,
            100_000,
            200_001,
            crate::protocol::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        ));
        assert_eq!(
            gate.snapshot().last_sample_result,
            crate::protocol::ctg1::DCC_SAMPLE_RESULT_STALE as u8
        );
        let stale = gate.snapshot();
        assert_eq!(stale.latest_end_us, Some(100_000));
        assert!(stale.rejected_samples >= 2);

        let mut gapped = Gate::new();
        assert!(gapped.accept_sample(1, 10_000, 100_000, 100_000));
        assert!(gapped.accept_sample(3, 20_000, 200_000, 200_000));
        assert!(gapped.snapshot().latest_gap);
        assert_eq!(gapped.snapshot().previous_end_us, None);
    }

    #[test]
    fn adaptive_delta_updates_at_200_ms_and_stays_bounded() {
        let mut gate = Gate::new();
        assert_eq!(gate.delta(), DELTA_MIN);
        assert!(gate.accept_sample(1, 0, 100_000, 100_000));
        assert!(gate.accept_sample(2, 0, 180_000, 180_000));
        assert_eq!(gate.delta(), DELTA_MIN);
        let _ = gate.admit(100, 199_999);
        assert_eq!(gate.delta(), DELTA_MIN);
        let _ = gate.admit(100, 200_000);
        assert_eq!(gate.delta(), 1_090_400);

        gate.set_delta(100 * Q, 200_000);
        assert_eq!(gate.delta(), DELTA_MAX);
        gate.set_delta(-Q, 200_000);
        assert_eq!(gate.delta(), DELTA_MIN);
    }

    #[test]
    fn idle_update_rescales_the_closed_gate_without_admitting_early() {
        let mut gate = Gate::new();
        assert_eq!(gate.admit(100, 0), 0);
        // 184 us / 0.0006, rounded up to whole microseconds.
        assert_eq!(gate.gate_open_us(), Some(306_667));
        assert!(gate.accept_sample(u32::MAX, 0, 100_000, 100_000));
        assert!(gate.accept_sample(0, 0, 200_000, 200_000));
        // The 200 ms update sets duty to 0.0010904. The remaining
        // 106667 / 306667 of the 168746 us interval rounds down to 58694 us.
        assert_eq!(gate.gate_open_us(), Some(258_694));
        assert_eq!(gate.admit(100, 258_693), DEFER_STATUS_BASE | 1);
        assert_eq!(gate.admit(100, 258_694), 0);
    }

    #[test]
    fn stale_samples_restore_restrictive_duty_fraction() {
        let mut gate = Gate::new();
        assert!(gate.accept_sample(1, 0, 100_000, 100_000));
        assert!(gate.accept_sample(2, 0, 200_000, 200_000));
        let _ = gate.admit(50, 200_000);
        assert_eq!(gate.delta(), 1_090_400);
        let _ = gate.admit(50, 300_001);
        assert_eq!(gate.delta(), DELTA_MIN);
    }

    #[test]
    fn annex_b_gate_defers_with_bounded_millisecond_status() {
        let mut gate = Gate::new();
        assert_eq!(gate.admit(1_000, 0), 0);
        assert_eq!(gate.gate_open_us(), Some(MAX_GATE_INTERVAL_US));
        assert_eq!(gate.admit(1_000, 1), DEFER_STATUS_BASE | 1_000);
        assert_eq!(gate.admit(1_000, 999_999), DEFER_STATUS_BASE | 1);
        assert_eq!(gate.admit(1_000, 1_000_000), 0);
    }

    #[test]
    fn airtime_estimate_uses_10_mhz_6_mbps_ofdm_bounds() {
        assert_eq!(estimate_airtime_us(0), 56);
        assert_eq!(estimate_airtime_us(100), 184);
        assert_eq!(estimate_airtime_us(300), 456);
        assert!(estimate_airtime_us(4_096) > estimate_airtime_us(100));
        assert_eq!(
            gate_interval_us(estimate_airtime_us(4_096), DELTA_MIN),
            1_000_000
        );
    }
}
