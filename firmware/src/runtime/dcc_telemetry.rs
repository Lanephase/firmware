//! Non-blocking, coherent DCC telemetry shared by the radio worker and CTG1 reader.
//!
//! Writers publish under the platform's short critical section. Readers use a
//! bounded-size seqlock copy and never acquire the DCC gate lock, so a query
//! cannot make the radio worker wait for diagnostics.

use core::sync::atomic::{fence, AtomicU32, Ordering};

use crate::{
    dcc::{self, GateSnapshot},
    protocol::{self as wire, DccSnapshot},
};

const UNAVAILABLE: u32 = wire::ctg1::DCC_SENTINEL_UNAVAILABLE_U32;
const NO_TIMESTAMP: u64 = u64::MAX;

struct AtomicSnapshot {
    sequence: AtomicU32,
    source: AtomicU32,
    latest_sequence: AtomicU32,
    latest_end_low: AtomicU32,
    latest_end_high: AtomicU32,
    latest_busy_us: AtomicU32,
    previous_end_low: AtomicU32,
    previous_end_high: AtomicU32,
    latest_gap: AtomicU32,
    filtered_cbr_valid: AtomicU32,
    filtered_cbr_ppm: AtomicU32,
    controller_duty_ppm: AtomicU32,
    gate_open_low: AtomicU32,
    gate_open_high: AtomicU32,
    estimated_airtime_us: AtomicU32,
    last_sample_result: AtomicU32,
    rejected_samples: AtomicU32,
    radio_queue_depth: AtomicU32,
    radio_queue_capacity: AtomicU32,
    radio_queue_high_water: AtomicU32,
    admissions: AtomicU32,
    deferrals: AtomicU32,
    timeouts: AtomicU32,
    driver_failures: AtomicU32,
}

impl AtomicSnapshot {
    const fn new() -> Self {
        Self {
            sequence: AtomicU32::new(0),
            source: AtomicU32::new(wire::ctg1::DCC_SOURCE_UNAVAILABLE),
            latest_sequence: AtomicU32::new(UNAVAILABLE),
            latest_end_low: AtomicU32::new(u32::MAX),
            latest_end_high: AtomicU32::new(u32::MAX),
            latest_busy_us: AtomicU32::new(UNAVAILABLE),
            previous_end_low: AtomicU32::new(u32::MAX),
            previous_end_high: AtomicU32::new(u32::MAX),
            latest_gap: AtomicU32::new(0),
            filtered_cbr_valid: AtomicU32::new(0),
            filtered_cbr_ppm: AtomicU32::new(0),
            controller_duty_ppm: AtomicU32::new(600),
            gate_open_low: AtomicU32::new(u32::MAX),
            gate_open_high: AtomicU32::new(u32::MAX),
            estimated_airtime_us: AtomicU32::new(0),
            last_sample_result: AtomicU32::new(wire::ctg1::DCC_SAMPLE_RESULT_NONE),
            rejected_samples: AtomicU32::new(0),
            radio_queue_depth: AtomicU32::new(0),
            radio_queue_capacity: AtomicU32::new(
                (crate::config::LAB_DCC && !crate::config::RX_ONLY) as u32,
            ),
            radio_queue_high_water: AtomicU32::new(0),
            admissions: AtomicU32::new(0),
            deferrals: AtomicU32::new(0),
            timeouts: AtomicU32::new(0),
            driver_failures: AtomicU32::new(0),
        }
    }

    fn write(&self, update: impl FnOnce(&Self)) {
        #[cfg(test)]
        let _test_guard = TEST_WRITER.lock().unwrap();
        critical_section::with(|_| {
            let version = self.sequence.load(Ordering::Relaxed);
            self.sequence
                .store(version.wrapping_add(1), Ordering::Release);
            fence(Ordering::SeqCst);
            update(self);
            fence(Ordering::SeqCst);
            self.sequence
                .store(version.wrapping_add(2) & !1, Ordering::Release);
        });
    }

    fn publish_gate(&self, gate: GateSnapshot, admission: Option<bool>) {
        self.write(|snapshot| {
            snapshot
                .source
                .store(u32::from(gate.source), Ordering::Relaxed);
            snapshot.latest_sequence.store(
                gate.latest_sequence.unwrap_or(UNAVAILABLE),
                Ordering::Relaxed,
            );
            store_timestamp(
                &snapshot.latest_end_low,
                &snapshot.latest_end_high,
                gate.latest_end_us,
            );
            snapshot.latest_busy_us.store(
                gate.latest_busy_us.unwrap_or(UNAVAILABLE),
                Ordering::Relaxed,
            );
            store_timestamp(
                &snapshot.previous_end_low,
                &snapshot.previous_end_high,
                gate.previous_end_us,
            );
            snapshot
                .latest_gap
                .store(gate.latest_gap as u32, Ordering::Relaxed);
            snapshot
                .filtered_cbr_valid
                .store(gate.filtered_cbr_valid as u32, Ordering::Relaxed);
            snapshot
                .filtered_cbr_ppm
                .store(gate.filtered_cbr_ppm, Ordering::Relaxed);
            snapshot
                .controller_duty_ppm
                .store(gate.controller_duty_ppm, Ordering::Relaxed);
            store_timestamp(
                &snapshot.gate_open_low,
                &snapshot.gate_open_high,
                gate.gate_open_us,
            );
            snapshot
                .estimated_airtime_us
                .store(gate.estimated_airtime_us, Ordering::Relaxed);
            snapshot
                .last_sample_result
                .store(u32::from(gate.last_sample_result), Ordering::Relaxed);
            snapshot
                .rejected_samples
                .store(gate.rejected_samples, Ordering::Relaxed);
            if let Some(admitted) = admission {
                let counter = if admitted {
                    &snapshot.admissions
                } else {
                    &snapshot.deferrals
                };
                counter.store(
                    counter.load(Ordering::Relaxed).wrapping_add(1),
                    Ordering::Relaxed,
                );
            }
        });
    }

    fn queue(&self, depth: u32, capacity: u32) {
        self.write(|snapshot| {
            let depth = depth.min(u32::from(u16::MAX));
            snapshot.radio_queue_depth.store(depth, Ordering::Relaxed);
            snapshot
                .radio_queue_capacity
                .store(capacity.min(u32::from(u16::MAX)), Ordering::Relaxed);
            let high_water = snapshot.radio_queue_high_water.load(Ordering::Relaxed);
            if depth > high_water {
                snapshot
                    .radio_queue_high_water
                    .store(depth, Ordering::Relaxed);
            }
        });
    }

    fn enqueued(&self) {
        self.write(|snapshot| {
            let high_water = snapshot.radio_queue_high_water.load(Ordering::Relaxed);
            if high_water < 1 {
                snapshot.radio_queue_high_water.store(1, Ordering::Relaxed);
            }
        });
    }

    fn tx_result(&self, status: i32) {
        self.write(|snapshot| {
            if status == wire::TIMEOUT {
                increment(&snapshot.timeouts);
            } else if status != wire::OK && !is_dcc_deferral(status) {
                increment(&snapshot.driver_failures);
            }
        });
    }

    fn read(&self, now_us: i64, raw_probe_enabled: bool) -> DccSnapshot {
        let raw = loop {
            let before = self.sequence.load(Ordering::Acquire);
            if before & 1 != 0 {
                continue;
            }
            let raw = RawSnapshot {
                source: self.source.load(Ordering::Relaxed),
                latest_sequence: self.latest_sequence.load(Ordering::Relaxed),
                latest_end_us: load_timestamp(&self.latest_end_low, &self.latest_end_high),
                latest_busy_us: self.latest_busy_us.load(Ordering::Relaxed),
                previous_end_us: load_timestamp(&self.previous_end_low, &self.previous_end_high),
                latest_gap: self.latest_gap.load(Ordering::Relaxed) != 0,
                filtered_cbr_valid: self.filtered_cbr_valid.load(Ordering::Relaxed) != 0,
                filtered_cbr_ppm: self.filtered_cbr_ppm.load(Ordering::Relaxed),
                controller_duty_ppm: self.controller_duty_ppm.load(Ordering::Relaxed),
                gate_open_us: load_timestamp(&self.gate_open_low, &self.gate_open_high),
                estimated_airtime_us: self.estimated_airtime_us.load(Ordering::Relaxed),
                last_sample_result: self.last_sample_result.load(Ordering::Relaxed),
                rejected_samples: self.rejected_samples.load(Ordering::Relaxed),
                radio_queue_depth: self.radio_queue_depth.load(Ordering::Relaxed),
                radio_queue_capacity: self.radio_queue_capacity.load(Ordering::Relaxed),
                radio_queue_high_water: self.radio_queue_high_water.load(Ordering::Relaxed),
                admissions: self.admissions.load(Ordering::Relaxed),
                deferrals: self.deferrals.load(Ordering::Relaxed),
                timeouts: self.timeouts.load(Ordering::Relaxed),
                driver_failures: self.driver_failures.load(Ordering::Relaxed),
            };
            fence(Ordering::SeqCst);
            if before == self.sequence.load(Ordering::Relaxed) {
                break raw;
            }
        };
        raw.to_wire(now_us, raw_probe_enabled)
    }
}

#[derive(Clone, Copy)]
struct RawSnapshot {
    source: u32,
    latest_sequence: u32,
    latest_end_us: Option<i64>,
    latest_busy_us: u32,
    previous_end_us: Option<i64>,
    latest_gap: bool,
    filtered_cbr_valid: bool,
    filtered_cbr_ppm: u32,
    controller_duty_ppm: u32,
    gate_open_us: Option<i64>,
    estimated_airtime_us: u32,
    last_sample_result: u32,
    rejected_samples: u32,
    radio_queue_depth: u32,
    radio_queue_capacity: u32,
    radio_queue_high_water: u32,
    admissions: u32,
    deferrals: u32,
    timeouts: u32,
    driver_failures: u32,
}

impl RawSnapshot {
    fn to_wire(self, now_us: i64, raw_probe_enabled: bool) -> DccSnapshot {
        let latest_age = self
            .latest_end_us
            .map(|end| now_us.saturating_sub(end).max(0));
        let validity = match latest_age {
            None => wire::ctg1::DCC_VALIDITY_UNAVAILABLE,
            Some(age) if age <= dcc::WINDOW_US => wire::ctg1::DCC_VALIDITY_FRESH,
            Some(_) => wire::ctg1::DCC_VALIDITY_STALE,
        } as u8;
        let fallback_reason = match (latest_age, self.latest_end_us) {
            (None, _) => wire::ctg1::DCC_FALLBACK_NO_SAMPLE,
            (Some(age), _) if age > dcc::WINDOW_US => wire::ctg1::DCC_FALLBACK_STALE,
            (_, Some(_)) if self.previous_end_us.is_some() => {
                let previous_age = self
                    .previous_end_us
                    .map(|end| now_us.saturating_sub(end).max(0))
                    .unwrap_or(i64::MAX);
                if previous_age <= 2 * dcc::WINDOW_US {
                    wire::ctg1::DCC_FALLBACK_NONE
                } else {
                    wire::ctg1::DCC_FALLBACK_STALE
                }
            }
            (_, Some(_)) if self.latest_gap => wire::ctg1::DCC_FALLBACK_SEQUENCE_OR_TIME_GAP,
            _ => wire::ctg1::DCC_FALLBACK_WAITING_FOR_PAIR,
        } as u8;
        let measurement_flags = if raw_probe_enabled {
            wire::ctg1::DCC_MEASUREMENT_FLAG_RAW_CCA_PROBE_ENABLED
        } else {
            0
        };
        DccSnapshot {
            uptime_ms: (now_us.max(0) / 1000).min(i64::from(u32::MAX)) as u32,
            source: if self.latest_end_us.is_some() {
                self.source.min(u32::from(u8::MAX)) as u8
            } else {
                wire::ctg1::DCC_SOURCE_UNAVAILABLE as u8
            },
            validity,
            fallback_reason,
            last_sample_result: self.last_sample_result.min(u32::from(u8::MAX)) as u8,
            sample_sequence: if self.latest_end_us.is_some() {
                self.latest_sequence
            } else {
                UNAVAILABLE
            },
            sample_age_us: latest_age
                .map(|age| age.min(i64::from(u32::MAX)) as u32)
                .unwrap_or(UNAVAILABLE),
            window_us: dcc::WINDOW_US as u32,
            busy_us: if self.latest_end_us.is_some() {
                self.latest_busy_us
            } else {
                UNAVAILABLE
            },
            filtered_cbr_ppm: if self.filtered_cbr_valid {
                self.filtered_cbr_ppm
            } else {
                UNAVAILABLE
            },
            controller_duty_ppm: self.controller_duty_ppm,
            gate_remaining_us: self
                .gate_open_us
                .map(|end| end.saturating_sub(now_us).max(0).min(i64::from(u32::MAX)) as u32)
                .unwrap_or(0),
            estimated_airtime_us: self.estimated_airtime_us,
            radio_queue_depth: self.radio_queue_depth.min(u32::from(u16::MAX)) as u16,
            radio_queue_capacity: self.radio_queue_capacity.min(u32::from(u16::MAX)) as u16,
            radio_queue_high_water: self.radio_queue_high_water.min(u32::from(u16::MAX)) as u16,
            admissions: self.admissions,
            deferrals: self.deferrals,
            timeouts: self.timeouts,
            driver_failures: self.driver_failures,
            rejected_samples: self.rejected_samples,
            measurement_flags,
        }
    }
}

const fn split_timestamp(value: Option<i64>) -> (u32, u32) {
    let raw = match value {
        Some(value) => value as u64,
        None => NO_TIMESTAMP,
    };
    (raw as u32, (raw >> 32) as u32)
}

fn store_timestamp(low: &AtomicU32, high: &AtomicU32, value: Option<i64>) {
    let (low_value, high_value) = split_timestamp(value);
    low.store(low_value, Ordering::Relaxed);
    high.store(high_value, Ordering::Relaxed);
}

fn load_timestamp(low: &AtomicU32, high: &AtomicU32) -> Option<i64> {
    let raw =
        (u64::from(high.load(Ordering::Relaxed)) << 32) | u64::from(low.load(Ordering::Relaxed));
    (raw != NO_TIMESTAMP).then_some(raw.min(i64::MAX as u64) as i64)
}

fn increment(counter: &AtomicU32) {
    counter.store(
        counter.load(Ordering::Relaxed).wrapping_add(1),
        Ordering::Relaxed,
    );
}

fn is_dcc_deferral(status: i32) -> bool {
    let status = status as u32;
    (0x0DCC_0001..=0x0DCC_03E8).contains(&status)
}

static DCC_SNAPSHOT: AtomicSnapshot = AtomicSnapshot::new();

#[cfg(test)]
static TEST_WRITER: std::sync::Mutex<()> = std::sync::Mutex::new(());

pub(super) fn publish_gate(gate: GateSnapshot, admission: Option<bool>) {
    DCC_SNAPSHOT.publish_gate(gate, admission);
}

pub(super) fn publish_queue(depth: u32, capacity: u32) {
    DCC_SNAPSHOT.queue(depth, capacity);
}

pub(super) fn publish_enqueued() {
    DCC_SNAPSHOT.enqueued();
}

pub(super) fn publish_tx_result(status: i32) {
    DCC_SNAPSHOT.tx_result(status);
}

pub(super) fn snapshot(now_us: i64) -> DccSnapshot {
    DCC_SNAPSHOT.read(now_us, crate::config::CCA_PROBE_ENABLED)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{sync::atomic::AtomicBool, thread};

    #[test]
    fn maps_missing_idle_fresh_stale_and_gapped_measurements() {
        let snapshot = AtomicSnapshot::new();
        let mut gate = crate::dcc::Gate::new();
        snapshot.publish_gate(gate.snapshot(), None);
        let missing = snapshot.read(100_000, false);
        assert_eq!(missing.source, wire::ctg1::DCC_SOURCE_UNAVAILABLE as u8);
        assert_eq!(missing.validity, wire::ctg1::DCC_VALIDITY_UNAVAILABLE as u8);
        assert_eq!(
            missing.fallback_reason,
            wire::ctg1::DCC_FALLBACK_NO_SAMPLE as u8
        );
        assert_eq!(missing.sample_age_us, UNAVAILABLE);
        assert_eq!(missing.busy_us, UNAVAILABLE);
        assert_eq!(missing.filtered_cbr_ppm, UNAVAILABLE);

        assert!(gate.accept_sample_from(
            7,
            0,
            100_000,
            100_000,
            wire::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
        ));
        snapshot.publish_gate(gate.snapshot(), None);
        let idle = snapshot.read(100_100, false);
        assert_eq!(idle.source, wire::ctg1::DCC_SOURCE_EXTERNAL_USB as u8);
        assert_eq!(idle.validity, wire::ctg1::DCC_VALIDITY_FRESH as u8);
        assert_eq!(idle.sample_age_us, 100);
        assert_eq!(idle.busy_us, 0);
        assert_eq!(
            idle.fallback_reason,
            wire::ctg1::DCC_FALLBACK_WAITING_FOR_PAIR as u8
        );

        let stale = snapshot.read(200_001, false);
        assert_eq!(stale.validity, wire::ctg1::DCC_VALIDITY_STALE as u8);
        assert_eq!(stale.fallback_reason, wire::ctg1::DCC_FALLBACK_STALE as u8);
        assert_eq!(snapshot.read(100_100, false), idle);

        let mut gapped = crate::dcc::Gate::new();
        assert!(gapped.accept_sample(1, 10_000, 100_000, 100_000));
        assert!(gapped.accept_sample(3, 20_000, 200_000, 200_000));
        snapshot.publish_gate(gapped.snapshot(), None);
        let gap = snapshot.read(200_000, true);
        assert_eq!(gap.validity, wire::ctg1::DCC_VALIDITY_FRESH as u8);
        assert_eq!(
            gap.fallback_reason,
            wire::ctg1::DCC_FALLBACK_SEQUENCE_OR_TIME_GAP as u8
        );
        assert_eq!(
            gap.measurement_flags,
            wire::ctg1::DCC_MEASUREMENT_FLAG_RAW_CCA_PROBE_ENABLED
        );
    }

    #[test]
    fn counters_wrap_at_u32_and_separate_timeouts_from_driver_failures() {
        let snapshot = AtomicSnapshot::new();
        snapshot.admissions.store(u32::MAX, Ordering::Relaxed);
        snapshot.deferrals.store(u32::MAX, Ordering::Relaxed);
        snapshot.timeouts.store(u32::MAX, Ordering::Relaxed);
        snapshot.driver_failures.store(u32::MAX, Ordering::Relaxed);
        snapshot.queue(0, 1);
        snapshot.tx_result(wire::TIMEOUT);
        snapshot.tx_result(0x0DCC_0001);
        snapshot.tx_result(wire::NO_MEM);
        let wrapped = snapshot.read(0, false);
        assert_eq!(wrapped.timeouts, 0);
        assert_eq!(wrapped.driver_failures, 0);
        assert_eq!(wrapped.admissions, u32::MAX);
        assert_eq!(wrapped.deferrals, u32::MAX);
    }

    #[test]
    fn seqlock_snapshot_is_coherent_during_concurrent_reads() {
        let snapshot = AtomicSnapshot::new();
        let done = AtomicBool::new(false);
        let writer_done = &done;
        thread::scope(|scope| {
            scope.spawn(|| {
                for value in 1..50_000u32 {
                    snapshot.write(|state| {
                        state.admissions.store(value, Ordering::Relaxed);
                        state.deferrals.store(value, Ordering::Relaxed);
                        state.timeouts.store(value, Ordering::Relaxed);
                    });
                }
                writer_done.store(true, Ordering::Release);
            });
            for _ in 0..4 {
                scope.spawn(|| {
                    while !done.load(Ordering::Acquire) {
                        let raw = snapshot.read(0, false);
                        assert_eq!(raw.admissions, raw.deferrals);
                        assert_eq!(raw.admissions, raw.timeouts);
                    }
                });
            }
        });
    }
}
