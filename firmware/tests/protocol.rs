use lanephase_firmware::protocol::*;

// Independent wire oracle follows the original upstream host CtgFrameEncoder: build a decoded
// little-endian record, append CRC-32, then COBS encode. It never generates or
// modifies an over-the-air 802.11 packet.
fn bitwise_crc(bytes: &[u8]) -> u32 {
    let mut crc = !0u32;
    for &byte in bytes {
        crc ^= byte as u32;
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb88320 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc
}
fn frame(mut raw: Vec<u8>) -> Vec<u8> {
    raw.extend(bitwise_crc(&raw).to_le_bytes());
    cobs(&raw)
}
fn cobs(raw: &[u8]) -> Vec<u8> {
    let mut out = vec![0];
    let mut code_pos = 0;
    let mut code = 1;
    for &b in raw {
        if b == 0 {
            out[code_pos] = code;
            code_pos = out.len();
            out.push(0);
            code = 1;
        } else {
            out.push(b);
            code += 1;
            if code == 255 {
                out[code_pos] = code;
                code_pos = out.len();
                out.push(0);
                code = 1;
            }
        }
    }
    out[code_pos] = code;
    out.push(0);
    out
}
fn tx_raw(id: u32, bytes: &[u8]) -> Vec<u8> {
    let mut raw = b"CTG1\x01\x02\x10\x00".to_vec();
    raw.extend(id.to_le_bytes());
    raw.extend((bytes.len() as u16).to_le_bytes());
    raw.extend(1u16.to_le_bytes());
    raw.extend(bytes);
    raw
}
fn decode(bytes: &[u8]) -> Vec<u8> {
    let mut d = Decoder::new();
    let mut records = Vec::new();
    for &b in bytes {
        if let Some(r) = d.push(b) {
            records.push(r.to_vec());
        }
    }
    assert_eq!(records.len(), 1);
    records.remove(0)
}
#[test]
fn raw_completion_never_implies_link_delivery() {
    let lab = lanephase_firmware::config::LAB_DCC && !lanephase_firmware::config::RX_ONLY;
    let mut packet = [0u8; 100];
    packet[0] = 8;
    packet[4] = 2;
    packet[9] = 42;
    packet[10] = 2;
    packet[15] = 43;
    packet[30..34].copy_from_slice(&[137, 71, 0x12, 0]);
    let flags = TX_REPORT | TX_COMPACT_RESULT;
    let mut request = tx_raw(42, &packet);
    request[14..16].copy_from_slice(&flags.to_le_bytes());
    assert_eq!(
        matches!(
            parse_record(&decode(&frame(request)), false),
            Request::Transmit { flags: 6, .. }
        ),
        lab
    );
    assert!(!tx_report(flags | TX_SYSTEM_SEQUENCE, &packet));
    assert!(!tx_report(flags, &packet[..35]));
    for (status, flags, raw, expected) in [
        (OK, flags, 0, 1),
        (OK, flags, 0x0a02, 0x0a02),
        (OK, flags, 0x0a03, 0x0a03),
        (OK, flags, 4, 1),
        (OK, 3, 2, 0),
        (TIMEOUT, flags, 3, 0),
        (0x0DCC_0001, flags, 2, 0),
    ] {
        let mut out = [0u8; 64];
        let n = encode_tx_report(&mut out, 42, status, 100, &packet, flags, raw).unwrap();
        let data = decode(&out[..n]);
        assert_eq!(data.len(), 24);
        assert_eq!(
            u16::from_le_bytes([data[18], data[19]]),
            if lab { expected } else { 0 }
        );
        assert_eq!(
            u32::from_le_bytes(data[20..24].try_into().unwrap()),
            bitwise_crc(&data[..20])
        );
    }
    packet[4..10].fill(0xff);
    assert!(!tx_report(flags, &packet));
}

#[test]
fn standard_crc_vector() {
    assert_eq!(crc32(b"123456789"), 0xcbf43926);
}

#[test]
fn dcc_diagnostics_request_is_versioned_correlated_and_strict() {
    let mut request = b"CTG1\x01\x0f\x10\x00".to_vec();
    request.extend(0x12345678u32.to_le_bytes());
    request.extend(ctg1::DCC_MAJOR.to_le_bytes());
    request.extend(ctg1::DCC_MINOR.to_le_bytes());
    let decoded = decode(&frame(request.clone()));
    assert_eq!(
        parse_record(&decoded, true),
        Request::DccDiagnostics {
            id: 0x12345678,
            major: 1,
            minor: 1,
        }
    );
    assert_eq!(parse_record(&decoded, false), parse_record(&decoded, true));

    let mut bad_crc = decoded.clone();
    bad_crc[12] ^= 1;
    assert_eq!(parse_record(&bad_crc, true), Request::Ignore);
    for (header_len, payload) in [(15u16, &request[8..]), (16, &request[8..request.len() - 1])] {
        let mut malformed = b"CTG1\x01\x0f".to_vec();
        malformed.extend(header_len.to_le_bytes());
        malformed.extend(payload);
        assert_eq!(
            parse_record(&decode(&frame(malformed)), true),
            Request::Ignore
        );
    }
    let mut future = request;
    future[14..16].copy_from_slice(&2u16.to_le_bytes());
    assert!(matches!(
        parse_record(&decode(&frame(future)), true),
        Request::DccDiagnostics {
            major: 1,
            minor: 2,
            ..
        }
    ));
}

#[test]
fn dcc_snapshot_is_complete_versioned_and_keeps_missing_distinct_from_idle() {
    let snapshot = DccSnapshot {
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
    };
    let mut out = [0; MAX_ENCODED];
    let n = encode_dcc_snapshot(&mut out, 0x12345678, 1, 1, snapshot).unwrap();
    let raw = decode(&out[..n]);
    assert_eq!(raw.len(), usize::from(ctg1::DCC_SNAPSHOT_HEADER) + 4);
    assert_eq!(&raw[..8], b"CTG1\x01\x10\x5c\x00");
    assert_eq!(&raw[8..12], &0x12345678u32.to_le_bytes());
    assert_eq!(&raw[12..20], &[1, 0, 1, 0, 72, 0, 0, 0]);
    assert_eq!(&raw[20..24], &3000u32.to_le_bytes());
    assert_eq!(&raw[24..28], &[1, 1, 0, 1]);
    assert_eq!(&raw[28..32], &7u32.to_le_bytes());
    assert_eq!(
        &raw[32..44],
        &[1000u32, 100_000, 62_500]
            .into_iter()
            .flat_map(u32::to_le_bytes)
            .collect::<Vec<_>>()
    );
    assert_eq!(u32::from_le_bytes(raw[44..48].try_into().unwrap()), 500_000);
    assert_eq!(u32::from_le_bytes(raw[48..52].try_into().unwrap()), 600);
    assert_eq!(u16::from_le_bytes(raw[60..62].try_into().unwrap()), 0);
    assert_eq!(u16::from_le_bytes(raw[62..64].try_into().unwrap()), 1);
    assert_eq!(u16::from_le_bytes(raw[64..66].try_into().unwrap()), 1);
    assert_eq!(&raw[66..68], &[0, 0]);
    for (offset, value) in [(68, 2), (72, 3), (76, 4), (80, 5), (84, 6), (88, 1)] {
        assert_eq!(
            u32::from_le_bytes(raw[offset..offset + 4].try_into().unwrap()),
            value
        );
    }
    assert_eq!(
        u32::from_le_bytes(raw[raw.len() - 4..].try_into().unwrap()),
        crc32(&raw[..raw.len() - 4])
    );

    let n = encode_dcc_snapshot(&mut out, 9, 2, 0, snapshot).unwrap();
    let unsupported = decode(&out[..n]);
    assert_eq!(unsupported[18], ctg1::DCC_STATUS_UNSUPPORTED_VERSION as u8);
    assert_eq!(
        u32::from_le_bytes(unsupported[40..44].try_into().unwrap()),
        ctg1::DCC_SENTINEL_UNAVAILABLE_U32
    );
    let unavailable = DccSnapshot::unavailable();
    assert_eq!(unavailable.busy_us, ctg1::DCC_SENTINEL_UNAVAILABLE_U32);
    assert_ne!(unavailable.busy_us, 0);
}
#[test]
fn request_survives_every_fragment_boundary() {
    let packet: Vec<_> = (0..MAX_PACKET).map(|i| i as u8).collect();
    let wire = frame(tx_raw(0x78563412, &packet));
    for split in 0..wire.len() {
        let mut d = Decoder::new();
        let mut count = 0;
        for chunk in [&wire[..split], &wire[split..]] {
            for &b in chunk {
                if let Some(r) = d.push(b) {
                    assert_eq!(
                        parse_record(r, true),
                        if lanephase_firmware::config::RX_ONLY {
                            Request::Reject {
                                id: 0x78563412,
                                status: NOT_SUPPORTED,
                                len: packet.len() as u16,
                            }
                        } else {
                            Request::Transmit {
                                id: 0x78563412,
                                flags: 1,
                                packet: &packet,
                            }
                        }
                    );
                    count += 1;
                }
            }
        }
        assert_eq!(count, 1);
    }
}
#[test]
fn crc_and_size_errors_are_correlated() {
    let mut r = decode(&frame(tx_raw(7, &[1, 2, 3])));
    r[16] ^= 1;
    assert_eq!(
        parse_record(&r, true),
        Request::Reject {
            id: 7,
            len: 3,
            status: INVALID_CRC
        }
    );
    for packet in [vec![], vec![1; MAX_PACKET + 1]] {
        let mut raw = tx_raw(8, &packet);
        raw.extend(bitwise_crc(&raw).to_le_bytes());
        assert_eq!(
            parse_record(&raw, true),
            Request::Reject {
                id: 8,
                len: packet.len() as u16,
                status: INVALID_SIZE
            }
        );
    }
    let mut raw = tx_raw(9, &[1, 2]);
    raw[12] = 10;
    let decoded = decode(&frame(raw));
    assert_eq!(
        parse_record(&decoded, true),
        Request::Reject {
            id: 9,
            len: 10,
            status: INVALID_SIZE
        }
    );
}
#[test]
fn enrollment_is_usb_only() {
    let raw = decode(&frame(b"CTG1\x01\x04\x0c\x00\x01\x00\x00\x00".to_vec()));
    assert_eq!(parse_record(&raw, true), Request::Enroll);
    assert_eq!(parse_record(&raw, false), Request::Ignore);
}
#[test]
fn capture_matches_legacy_layout_and_crc() {
    let mut packet = vec![0x08, 0, 0, 0];
    packet.extend([255; 6]);
    packet.extend([0; 32]);
    let mut out = [0; MAX_ENCODED];
    let n = encode_capture(
        &mut out,
        0x12345678,
        5900,
        CaptureMeta {
            timestamp_us: 0x0102030405060708,
            rssi: -76,
            wifi_type: 2,
            rx_state: 0,
        },
        &packet,
    )
    .unwrap();
    let mut expected = b"CTG1\x01\x01\x20\x00\x01\x00".to_vec();
    expected.extend(0x12345678u32.to_le_bytes());
    expected.extend(0x0102030405060708u64.to_le_bytes());
    expected.extend(5900u16.to_le_bytes());
    expected.extend(42u16.to_le_bytes());
    expected.extend(42u16.to_le_bytes());
    expected.extend([(-76i8) as u8, 2, 0, 0]);
    expected.extend(packet);
    assert_eq!(&out[..n], frame(expected));
}
#[test]
fn results_echo_only_successful_payloads() {
    let mut out = [0; MAX_ENCODED];
    for status in [OK, NO_MEM, INVALID_CRC] {
        let n = encode_result(&mut out, 42, status, 3, &[0, 1, 255]).unwrap();
        let mut expected = b"CTG1\x01\x03\x14\x00".to_vec();
        expected.extend(42u32.to_le_bytes());
        expected.extend(status.to_le_bytes());
        expected.extend([3, 0, 0, 0]);
        if status == OK {
            expected.extend([0, 1, 255]);
        }
        assert_eq!(&out[..n], frame(expected));
    }
}
#[test]
fn enrollment_response_matches_reference() {
    let mut out = [0; MAX_ENCODED];
    for status in [OK, NO_MEM] {
        let n = encode_enrollment(&mut out, status).unwrap();
        let mut expected = b"CTG1\x01\x05\x10\x00".to_vec();
        expected.extend(status.to_le_bytes());
        expected.extend([(status == OK) as u8, 0, 0, 0]);
        assert_eq!(&out[..n], frame(expected));
    }
}
#[test]
fn overlong_record_is_discarded_until_delimiter() {
    let valid = frame(tx_raw(1, &[5]));
    let mut d = Decoder::new();
    for _ in 0..MAX_ENCODED + 20 {
        assert!(d.push(1).is_none());
    }
    // A syntactically valid suffix must not be treated as a fresh record.
    for &b in &valid {
        assert!(d.push(b).is_none());
    }
    let mut records = 0;
    for &b in &valid {
        records += usize::from(d.push(b).is_some());
    }
    assert_eq!(records, 1);
}
#[test]
fn loss_and_reconnect_do_not_join_records() {
    let valid = frame(tx_raw(1, &[5, 6, 7]));
    let mut d = Decoder::new();
    for &b in &valid[..6] {
        assert!(d.push(b).is_none());
    }
    d.gap();
    for &b in &valid[6..] {
        assert!(d.push(b).is_none());
    }
    d.reset();
    assert!(valid.iter().any(|&b| d.push(b).is_some()));
}
#[test]
fn output_capacity_and_full_size_records() {
    for bytes in [
        vec![0; MAX_PACKET],
        vec![255; MAX_PACKET],
        (0..MAX_PACKET).map(|n| n as u8).collect(),
    ] {
        let mut out = [0; MAX_ENCODED];
        let n = encode_result(&mut out, 0, OK, MAX_PACKET as u16, &bytes).unwrap();
        let raw = decode(&out[..n]);
        assert_eq!(&raw[20..raw.len() - 4], bytes);
        assert_eq!(
            crc32(&raw[..raw.len() - 4]),
            u32::from_le_bytes(raw[raw.len() - 4..].try_into().unwrap())
        );
    }
    let needed = encode_enrollment(&mut [0; MAX_ENCODED], OK).unwrap();
    for len in 0..needed {
        assert!(encode_enrollment(&mut vec![0; len], OK).is_err());
    }
}
#[test]
fn arbitrary_malformed_streams_never_panic_and_resynchronize() {
    let mut d = Decoder::new();
    let mut state = 1234567u32;
    for _ in 0..100_000 {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        if let Some(raw) = d.push(state as u8) {
            let _ = parse_record(raw, true);
        }
    }
    d.push(0);
    let valid = frame(tx_raw(1, &[1]));
    assert!(valid.iter().any(|&b| d.push(b).is_some()));
}

#[test]
fn statistics_layout_and_crc_are_stable() {
    let stats = Statistics {
        uptime_ms: 123_456,
        sample_ms: 1_000,
        wifi_rx_pps: 77,
        capture_pps: 75,
        usb_capture_tx_pps: 74,
        ble_capture_tx_pps: 73,
        usb_bytes_per_sec: 45_000,
        ble_bytes_per_sec: 41_000,
        ble_notifications_per_sec: 92,
        rx_no_buffer_total: 2,
        rx_too_large_total: 3,
        ble_input_drops_total: 4,
        usb_output_drops_total: 5,
        ble_output_drops_total: 6,
        usb_partial_write_drops_total: 7,
        ble_notify_failures_total: 8,
        wifi_rx_packets_total: 9_000,
        capture_packets_total: 8_900,
        usb_capture_packets_total: 8_800,
        ble_capture_packets_total: 8_700,
        flags: STATS_USB_CONNECTED | STATS_BLE_CONNECTED | STATS_BLE_SECURED,
        usb_queue_depth: 1,
        usb_queue_capacity: 4,
        ble_queue_depth: 2,
        ble_queue_capacity: 12,
        ble_mtu: 517,
        ble_conn_interval: 6,
        ble_conn_latency: 0,
        ble_supervision_timeout: 400,
        ble_tx_phy: 2,
        ble_rx_phy: 2,
    };
    let mut out = [0; MAX_ENCODED];
    let n = encode_statistics(&mut out, stats).unwrap();
    let raw = decode(&out[..n]);
    assert_eq!(&raw[..8], b"CTG1\x01\x06\x70\x00");
    assert_eq!(raw.len(), STATISTICS_HEADER_LEN as usize + 4);
    assert_eq!(
        u32::from_le_bytes(raw[8..12].try_into().unwrap()),
        stats.uptime_ms
    );
    assert_eq!(
        u32::from_le_bytes(raw[16..20].try_into().unwrap()),
        stats.wifi_rx_pps
    );
    assert_eq!(
        u16::from_le_bytes(raw[100..102].try_into().unwrap()),
        stats.ble_mtu
    );
    assert_eq!(raw[108], stats.ble_tx_phy);
    assert_eq!(raw[109], stats.ble_rx_phy);
    assert_eq!(
        crc32(&raw[..raw.len() - 4]),
        u32::from_le_bytes(raw[raw.len() - 4..].try_into().unwrap())
    );
}
#[test]
fn firmware_update_checks_record_shape_on_both_transports() {
    let mut request = b"CTG1\x01\x07\x14\x00".to_vec();
    request.extend_from_slice(&43_u32.to_le_bytes());
    request.extend_from_slice(&[2, 0, 0, 0]);
    request.extend_from_slice(&1024_u32.to_le_bytes());
    request.extend_from_slice(&[1, 2, 3]);
    request.extend_from_slice(&crc32(&request).to_le_bytes());

    for usb in [true, false] {
        assert_eq!(
            parse_record(&request, usb),
            Request::Update {
                id: 43,
                operation: 2,
                value: 1024,
                data: &[1, 2, 3],
            }
        );
    }
    request[13] = 1;
    let n = request.len();
    let crc = crc32(&request[..n - 4]);
    request[n - 4..].copy_from_slice(&crc.to_le_bytes());
    assert_eq!(parse_record(&request, true), Request::Ignore);
    assert_eq!(parse_record(&request, false), Request::Ignore);
}

#[test]
fn compact_result_is_per_request_and_keeps_correlation_and_length() {
    let packet = [0xff; MAX_PACKET];
    let mut out = [0; MAX_ENCODED];
    for flags in [0, 1, 2, 3, 0x8001u16] {
        let mut request = tx_raw(u32::MAX, &packet);
        request[14..16].copy_from_slice(&flags.to_le_bytes());
        let raw = decode(&frame(request));
        if lanephase_firmware::config::RX_ONLY {
            assert_eq!(
                parse_record(&raw, false),
                Request::Reject {
                    id: u32::MAX,
                    status: NOT_SUPPORTED,
                    len: MAX_PACKET as u16
                }
            );
            continue;
        }
        let Request::Transmit {
            id,
            flags: parsed,
            packet: body,
        } = parse_record(&raw, false)
        else {
            panic!()
        };
        assert_eq!(parsed, flags);
        let n = encode_tx_result(&mut out, id, OK, body.len() as u16, body, parsed).unwrap();
        let reply = decode(&out[..n]);
        let mut expected = b"CTG1\x01\x03\x14\x00".to_vec();
        expected.extend(u32::MAX.to_le_bytes());
        expected.extend(0i32.to_le_bytes());
        expected.extend((MAX_PACKET as u16).to_le_bytes());
        expected.extend([0, 0]);
        if flags & 2 == 0 {
            expected.extend(packet);
        } else {
            assert_eq!(n, 26);
        }
        expected.extend(bitwise_crc(&expected).to_le_bytes());
        assert_eq!(reply, expected);
    }
}

#[test]
fn compact_result_preserves_errors_and_rejects_truncation() {
    let mut out = [0; 26];
    for status in [
        NO_MEM,
        INVALID_SIZE,
        INVALID_CRC,
        INVALID_STATE,
        NOT_SUPPORTED,
        TIMEOUT,
        -1,
    ] {
        let n = encode_tx_result(&mut out, 1, status, 999, &[], TX_COMPACT_RESULT).unwrap();
        let mut legacy = [0; 26];
        assert_eq!(encode_result(&mut legacy, 1, status, 999, &[]), Ok(n));
        assert_eq!(out, legacy);
    }
    assert!(encode_tx_result(&mut out, 1, OK, 2, &[1], TX_COMPACT_RESULT).is_err());
    assert!(encode_tx_result(&mut out[..25], 1, OK, 1, &[1], TX_COMPACT_RESULT).is_err());
}

#[test]
fn full_ota_chunk_survives_small_capture_profiles() {
    let mut raw = b"CTG1\x01\x07\x14\x00".to_vec();
    raw.extend(1u32.to_le_bytes());
    raw.extend(2u32.to_le_bytes());
    raw.extend(0u32.to_le_bytes());
    raw.extend([0xff; 1024]);
    let record = decode(&frame(raw));
    assert!(matches!(parse_record(&record,false), Request::Update{data,..} if data.len()==1024));
}

#[test]
fn discovery_is_read_only_correlated_and_strict() {
    let raw = b"CTG1\x01\x09\x0c\x00\x78\x56\x34\x12";
    let mut query = decode(&frame(raw.to_vec()));
    for usb in [true, false] {
        assert_eq!(
            parse_record(&query, usb),
            Request::Identity { id: 0x12345678 }
        );
        let mut extra = raw.to_vec();
        extra.push(0);
        assert_eq!(parse_record(&decode(&frame(extra)), usb), Request::Ignore);
        let mut bad = raw.to_vec();
        bad[6] = 11;
        assert_eq!(parse_record(&decode(&frame(bad)), usb), Request::Ignore);
    }
    query[8] ^= 1;
    assert_eq!(parse_record(&query, false), Request::Ignore);
    let mut version = [0; 32];
    version[..18].copy_from_slice(b"0.9.0@abcdef012345");
    let mut out = [0; 64];
    let len = encode_identity(&mut out, 0x12345678, 1, &version).unwrap();
    let mut expected = b"CTG1\x01\x0a\x30\x00\x78\x56\x34\x12\x01\0\0\0".to_vec();
    expected.extend(version);
    assert_eq!(&out[..len], frame(expected));
    assert!(encode_identity(&mut out[..len - 1], 0, 0, &[0; 32]).is_err());
}

#[test]
fn receive_only_keeps_queries_but_blocks_radio_requests() {
    let tx = decode(&frame(tx_raw(13, &[0; 32])));
    let query = decode(&frame(b"CTG1\x01\x09\x0c\x00\x01\0\0\0".to_vec()));
    for usb in [true, false] {
        assert_eq!(parse_record(&query, usb), Request::Identity { id: 1 });
        if lanephase_firmware::config::RX_ONLY {
            assert_eq!(
                parse_record(&tx, usb),
                Request::Reject {
                    id: 13,
                    len: 32,
                    status: NOT_SUPPORTED
                }
            );
        } else {
            assert!(matches!(
                parse_record(&tx, usb),
                Request::Transmit { id: 13, .. }
            ));
        }
    }
}

#[test]
fn lab_credentials_are_ble_only_versioned_and_bounded() {
    for (op, len) in [0, 97, 32, 192, 72, 32, 32, 32].into_iter().enumerate() {
        let op = op as u8;
        let mut raw = b"CTG1\x01\x0b\x10\0".to_vec();
        raw.extend(123u32.to_le_bytes());
        raw.extend([op, 1, 0, 0]);
        raw.resize(16 + len, 0x55);
        let mut valid = decode(&frame(raw.clone()));
        assert!(
            matches!(parse_record(&valid,false),Request::Credentials{id:123,op:o,payload} if o==op && payload.len()==len)
        );
        assert!(matches!(parse_record(&valid, true), Request::Ignore));
        valid[8] ^= 1;
        assert!(matches!(parse_record(&valid, false), Request::Ignore));
        for (index, value) in [(12, 8), (13, 2), (14, 1), (15, 1)] {
            let mut bad = raw.clone();
            bad[index] = value;
            assert!(matches!(
                parse_record(&decode(&frame(bad)), false),
                Request::Ignore
            ));
        }
        raw.push(0);
        assert!(matches!(
            parse_record(&decode(&frame(raw)), false),
            Request::Ignore
        ));
        let mut reply = [0; 218];
        let n = encode_credentials(&mut reply, 123, op, 0, &[42; 196]).unwrap();
        assert_eq!(n, 218);
        let decoded = decode(&reply);
        assert_eq!(&decoded[12..16], &[op, 1, 0, 0]);
        assert_eq!(&decoded[16..212], &[42; 196]);
        assert_eq!(&decoded[212..], &bitwise_crc(&decoded[..212]).to_le_bytes());
    }
}

#[test]
fn discovery_profiles_and_layouts() {
    let mut out = [0; 64];
    for profile in 0..=2 {
        for slot in [0, ctg1::SLOT_4, ctg1::SLOT_8, ctg1::SLOT_16] {
            for authenticated in [false, true] {
                for busy in [false, true] {
                    let facts = Discovery {
                        profile,
                        slot,
                        authenticated,
                        busy,
                        certificates: true,
                        display: true,
                        license: authenticated,
                    };
                    let n = encode_capabilities(&mut out, 42, facts).unwrap();
                    let raw = decode(&out[..n]);
                    let word = |i| u32::from_le_bytes(raw[i..i + 4].try_into().unwrap());
                    assert_eq!(raw.len(), 44);
                    assert_eq!(word(8), 42);
                    assert_eq!(
                        u16::from_le_bytes(raw[12..14].try_into().unwrap()),
                        ctg1::MAJOR
                    );
                    assert_eq!(
                        u16::from_le_bytes(raw[14..16].try_into().unwrap()),
                        ctg1::MINOR
                    );
                    assert_eq!(word(28), slot);
                    assert_eq!(word(36), u32::from(profile));
                    let allowed = word(20);
                    assert_eq!(allowed & !word(16), 0);
                    assert_eq!(allowed & 35, 35);
                    let writable = slot != 0 && !busy;
                    assert_eq!(
                        allowed & 4 != 0,
                        writable && !lanephase_firmware::config::RX_ONLY
                    );
                    assert_eq!(allowed & 8 != 0, writable && authenticated && profile == 0);
                    assert_eq!(allowed & 16 != 0, writable && profile != 0);
                    assert_eq!(
                        allowed & ctg1::FEATURE_DCC_DIAGNOSTICS != 0,
                        lanephase_firmware::config::LAB_DCC && !lanephase_firmware::config::RX_ONLY
                    );
                    assert_eq!(allowed & ctg1::FEATURE_MAC_ACK, 0);
                    assert_eq!(word(16) & ctg1::FEATURE_LICENSE != 0, authenticated);
                    assert_eq!(allowed & ctg1::FEATURE_LICENSE != 0, authenticated && !busy);
                    assert_eq!(
                        allowed & ctg1::FEATURE_TX_REPORT != 0,
                        writable
                            && profile == 1
                            && lanephase_firmware::config::LAB_DCC
                            && !lanephase_firmware::config::RX_ONLY
                    );
                    assert!(encode_capabilities(&mut out[..n - 1], 42, facts).is_err());
                }
            }
        }
    }
    let raw = decode(&frame(b"CTG1\x01\x0d\x0c\x00\x2a\0\0\0".to_vec()));
    for usb in [false, true] {
        assert!(matches!(
            parse_record(&raw, usb),
            Request::Discover { id: 42 }
        ));
        for i in 0..raw.len() {
            let mut bad = raw.clone();
            bad[i] ^= 1;
            assert!(matches!(parse_record(&bad, usb), Request::Ignore));
            assert!(matches!(parse_record(&raw[..i], usb), Request::Ignore));
        }
    }
}

fn license_raw(id: u32, op: u8, payload: &[u8]) -> Vec<u8> {
    let mut raw = b"CTG1\x01\x11\x10\x00".to_vec();
    raw.extend(id.to_le_bytes());
    raw.extend([op, 1, 0, 0]);
    raw.extend(payload);
    raw
}

#[test]
fn license_requests_are_bounded_per_operation_on_both_transports() {
    for usb in [false, true] {
        for op in 0..8u8 {
            let range = ctg1::LICENSE_MIN_LENGTHS
                .get(usize::from(op))
                .zip(ctg1::LICENSE_MAX_LENGTHS.get(usize::from(op)));
            for size in [0, 1, 31, 32, 33, 64, 65, 66, 67, 447, 448, 449] {
                let payload = vec![0x5a; size];
                let raw = decode(&frame(license_raw(7, op, &payload)));
                let valid = range.is_some_and(|(low, high)| (*low..=*high).contains(&size));
                match parse_record(&raw, usb) {
                    Request::License {
                        id: 7,
                        op: parsed,
                        payload: parsed_payload,
                    } => {
                        assert!(valid, "op {op} size {size}");
                        assert_eq!(parsed, op);
                        assert_eq!(parsed_payload, &payload[..]);
                    }
                    Request::Ignore => assert!(!valid, "op {op} size {size}"),
                    other => panic!("unexpected {other:?}"),
                }
            }
        }
    }
    let raw = decode(&frame(license_raw(7, ctg1::LICENSE_OP_STATUS, &[])));
    for i in 0..raw.len() {
        let mut bad = raw.clone();
        bad[i] ^= 1;
        assert!(matches!(parse_record(&bad, false), Request::Ignore));
    }
    let mut versioned = license_raw(7, 0, &[]);
    versioned[13] = 2;
    assert!(matches!(
        parse_record(&decode(&frame(versioned)), false),
        Request::Ignore
    ));
}

#[test]
fn license_reply_has_a_fixed_body() {
    let mut out = [0; 1200];
    let mut body = [0u8; ctg1::LICENSE_REPLY];
    body[0] = ctg1::LICENSE_FLAG_PROVISIONED;
    body[ctg1::LICENSE_REPLY - 1] = 0xa5;
    let n = encode_license(&mut out, 9, ctg1::LICENSE_OP_READ, 0, &body).unwrap();
    let raw = decode(&out[..n]);
    assert_eq!(
        raw.len(),
        usize::from(ctg1::LICENSED_HEADER) + ctg1::LICENSE_REPLY + 4
    );
    assert_eq!(&raw[..8], b"CTG1\x01\x12\x10\x00");
    assert_eq!(&raw[8..16], &[9, 0, 0, 0, ctg1::LICENSE_OP_READ, 1, 0, 0]);
    assert_eq!(&raw[16..16 + ctg1::LICENSE_REPLY], &body[..]);
    assert!(encode_license(&mut out[..n - 1], 9, 1, 0, &body).is_err());
}

#[test]
fn recovery_disables_radio_but_retains_authenticated_update() {
    let facts = Discovery {
        profile: ctg1::PROFILE_SIGNED_OPEN,
        slot: ctg1::SLOT_4,
        authenticated: true,
        busy: false,
        certificates: false,
        display: true,
        license: false,
    };
    let mut out = [0; 64];
    let n = encode_radio_capabilities(&mut out, 1, facts, false).unwrap();
    let raw = decode(&out[..n]);
    let mask = u32::from_le_bytes(raw[20..24].try_into().unwrap());
    assert_eq!(
        mask & (ctg1::FEATURE_CAPTURE
            | ctg1::FEATURE_LAB
            | ctg1::FEATURE_TX_REPORT
            | ctg1::FEATURE_MAC_ACK),
        0
    );
    assert_ne!(mask & ctg1::FEATURE_OTA, 0);
    let words = [1, 12, 257, 4096, 1024, 512, 0, 2];
    let n = encode_boot_fault(&mut out, words).unwrap();
    let mut expected = b"CTG1\x01\x13\x28\x00".to_vec();
    expected.extend(words.into_iter().flat_map(u32::to_le_bytes));
    assert_eq!(out[..n], frame(expected));
    assert!(encode_boot_fault(&mut out[..12], words).is_err());
}

#[test]
fn log_frames_are_usb_only_and_match_the_mac_fixture() {
    fn vector(key: &str) -> Vec<u8> {
        include_str!("../../protocol/receiver-logger.json")
            .split_once(&format!("\"{key}\": ["))
            .unwrap()
            .1
            .split_once(']')
            .unwrap()
            .0
            .split(',')
            .map(|s| s.trim().parse().unwrap())
            .collect()
    }
    let raw = decode(&vector("usbRequest"));
    assert_eq!(parse_record(&raw, false), Request::Ignore);
    assert_eq!(parse_record(&raw, true), Request::UsbLogRead(&raw[8..32]));
    let mut broken = raw.clone();
    broken[17] ^= 1;
    assert_eq!(parse_record(&broken, true), Request::Ignore);
    let mut short = raw[..31].to_vec();
    short[6] = 31;
    assert_eq!(parse_record(&decode(&frame(short)), true), Request::Ignore);
    let mut out = [0; MAX_ENCODED];
    let n = encode_usb_log(&mut out, 42, 2048, &[1, 0, 254, 255]).unwrap();
    assert_eq!(&out[..n], vector("usbReply"));
    let body = vec![0xff; MAX_PACKET.min(2048)];
    let n = encode_usb_log(&mut out, 1, 0, &body).unwrap();
    assert_eq!(&decode(&out[..n])[16..16 + body.len()], body);
}

#[test]
fn usb_presence_is_read_only() {
    let mut out = [0; 54];
    let mut version = [0; 32];
    version[..19].copy_from_slice(b"0.25.0@abcdef012345");
    let n = encode_usb_presence(&mut out, [0x12, 0x34], 1, &version).unwrap();
    let mut expected = b"CTG1\x01\x18\x30\x00\x01\x12\x34\x00\x01\0\0\0".to_vec();
    expected.extend(version);
    assert_eq!(&out[..n], frame(expected));
    let raw = decode(&out[..n]);
    assert_eq!(parse_record(&raw, true), Request::Ignore);
    assert_eq!(parse_record(&raw, false), Request::Ignore);
}

#[test]
fn usb_access_is_exact_and_cable_only() {
    let mut bytes = vec![0; 193];
    bytes[..10].copy_from_slice(b"CTG1\x01\x16\x08\x00\x01\x01");
    let request = decode(&frame(bytes.clone()));
    assert_eq!(
        parse_record(&request, true),
        Request::UsbAccess(&bytes[8..])
    );
    assert_eq!(parse_record(&request, false), Request::Ignore);
    bytes.pop();
    assert_eq!(parse_record(&decode(&frame(bytes)), true), Request::Ignore);
}
