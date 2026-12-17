#![allow(dead_code, unused_imports)]
mod config {
    pub const MAX_PACKET: usize = 2352;
    pub const RX_ONLY: bool = false;
    pub const LAB_DCC: bool = false;
    pub const DCC_CCA_CALIBRATED: bool = false;
}
#[path = "../../firmware/src/protocol.rs"]
mod wire;
use wire::*;
fn main() {
    let mut out = [0; 512];
    let mut version = [0; 32];
    version[..18].copy_from_slice(b"0.9.0@8af22ec5e464");
    let vectors = include_str!("vectors.hex");
    assert_eq!(vectors.lines().count(), 16);
    for (i, line) in vectors.lines().enumerate() {
        let bytes: Vec<u8> = (0..line.len())
            .step_by(2)
            .map(|p| u8::from_str_radix(&line[p..p + 2], 16).unwrap())
            .collect();
        let mut decoder = Decoder::new();
        for b in &bytes[..bytes.len() - 1] {
            assert!(decoder.push(*b).is_none());
        }
        let raw = decoder.push(0).unwrap();
        assert_eq!(raw[5] as usize, i + 1);
        let request = parse_record(raw, i == 3);
        let size = match (i + 1, request) {
            (1, _) => encode_capture(&mut out, 42, 0, Default::default(), b"x"),
            (
                2,
                Request::Transmit {
                    id: 42,
                    flags: 3,
                    packet: b"x",
                },
            ) => continue,
            (3, _) => encode_tx_result(&mut out, 42, 0, 1, b"x", 3),
            (4, Request::Enroll) => continue,
            (5, _) => encode_enrollment(&mut out, 0),
            (6, _) => encode_statistics(&mut out, Default::default()),
            (
                7,
                Request::Update {
                    id: 42,
                    operation: 4,
                    value: 0,
                    data: [],
                },
            ) => continue,
            (8, _) => encode_update_result(&mut out, 42, 259),
            (9, Request::Identity { id: 42 }) => continue,
            (10, _) => encode_identity(&mut out, 42, 0, &version),
            (
                11,
                Request::Credentials {
                    id: 42,
                    op: 0,
                    payload: [],
                },
            ) => continue,
            (12, _) => encode_credentials(&mut out, 42, 0, 0, &[0; 196]),
            (13, Request::Discover { id: 42 }) => continue,
            (14, _) => encode_capabilities(
                &mut out,
                42,
                Discovery {
                    display: true,
                    certificates: true,
                    authenticated: true,
                    slot: ctg1::SLOT_16,
                    ..Default::default()
                },
            ),
            (15, Request::DccDiagnostics { id: 42, major: 1, minor: 1 }) => continue,
            (16, _) => encode_dcc_snapshot(
                &mut out,
                42,
                1,
                1,
                DccSnapshot {
                    uptime_ms: 3000,
                    source: ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
                    validity: ctg1::DCC_VALIDITY_FRESH as u8,
                    fallback_reason: ctg1::DCC_FALLBACK_NONE as u8,
                    last_sample_result: ctg1::DCC_SAMPLE_RESULT_ACCEPTED as u8,
                    sample_sequence: 7,
                    sample_age_us: 1000,
                    window_us: 100_000,
                    busy_us: 62_500,
                    filtered_cbr_ppm: 500_000,
                    controller_duty_ppm: 600,
                    gate_remaining_us: 0,
                    estimated_airtime_us: 184,
                    radio_queue_depth: 0,
                    radio_queue_capacity: 1,
                    radio_queue_high_water: 1,
                    admissions: 2,
                    deferrals: 3,
                    timeouts: 4,
                    driver_failures: 5,
                    rejected_samples: 6,
                    measurement_flags: ctg1::DCC_MEASUREMENT_FLAG_RAW_CCA_PROBE_ENABLED,
                },
            ),
            _ => panic!("Unexpected record {}", i + 1),
        }
        .unwrap();
        assert_eq!(out[..size], bytes, "record {}", i + 1);
    }
}
