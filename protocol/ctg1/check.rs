#![allow(dead_code, unused_imports)]
mod config {
    pub const MAX_PACKET: usize = 2352;
    pub const RX_ONLY: bool = false;
}
#[path = "../../firmware/src/protocol.rs"]
mod wire;
use wire::*;
fn main() {
    let mut out = [0; 512];
    let mut version = [0; 32];
    version[..18].copy_from_slice(b"0.9.0@8af22ec5e464");
    let vectors = include_str!("vectors.hex");
    assert_eq!(vectors.lines().count(), 14);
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
            _ => panic!("Unexpected record {}", i + 1),
        }
        .unwrap();
        assert_eq!(out[..size], bytes, "record {}", i + 1);
    }
}
