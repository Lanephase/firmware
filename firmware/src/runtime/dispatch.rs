//! The per-transport input task: decode CTG1 records and answer each request
//! on the transport it came from.
use super::*;

const INPUT_BURST_BEFORE_YIELD: u8 = 4;

#[embassy_executor::task(pool_size = 2)]
pub(super) async fn input(usb: bool) {
    let queue = if usb { &USB_CHUNKS } else { &BLE_CHUNKS };
    let mut decoder = Decoder::new();
    let mut clock = RecordClock::default();
    let mut epoch = 0;
    let mut link_epoch = 0;
    let mut out = [0; MAX_ENCODED];
    let mut burst = 0u8;
    loop {
        let chunk = queue.receive().await;
        // Epoch changes invalidate any partial old record. A fresh connection
        // may start at its first byte; lost chunks require resync, see BLE shim.
        if chunk.epoch != epoch || chunk.link_epoch != link_epoch {
            decoder.reset();
            clock = RecordClock::default();
            epoch = chunk.epoch;
            link_epoch = chunk.link_epoch;
        }
        let origin = if usb {
            Origin::Usb
        } else {
            Origin::Ble(link_epoch)
        };
        for &byte in &chunk.bytes[..chunk.len] {
            let expires = clock.observe(byte, chunk.received_us);
            let Some(decoded) = decoder.push(byte) else {
                continue;
            };
            match wire::parse_record(decoded, usb) {
                Request::Transmit { id, flags, packet } => {
                    let expires_us =
                        bounded_tx_deadline_us(expires.unwrap_or(0), packet, config::LAB_DCC);
                    if RECOVERY.load(Ordering::Acquire) || unsafe { lp_update_pending() } {
                        origin.reject(&mut out, id, wire::INVALID_STATE, packet.len() as u16);
                    } else if unsafe { esp_timer_get_time() } >= expires_us {
                        origin.reject(&mut out, id, wire::TIMEOUT, packet.len() as u16);
                    } else if let Some(mut tx) = TX_POOL.try_acquire() {
                        tx.expires_us = expires_us;
                        tx.origin = origin;
                        tx.id = id;
                        tx.flags = flags;
                        tx.len = packet.len();
                        tx.bytes[..packet.len()].copy_from_slice(packet);
                        if TRANSMITS.try_send(tx).is_err() {
                            origin.reject(&mut out, id, wire::NO_MEM, packet.len() as u16);
                        }
                    } else {
                        origin.reject(&mut out, id, wire::NO_MEM, packet.len() as u16);
                    }
                }
                Request::Reject { id, len, status } => origin.reject(&mut out, id, status, len),
                Request::UsbAccess(request) => {
                    #[cfg(target_os = "none")]
                    if !RECOVERY.load(Ordering::Acquire) && !unsafe { lp_update_pending() } {
                        let mut reply = [0; 84];
                        // SAFETY: USB parser validated 185 input bytes. C writes exactly 84.
                        unsafe { lp_access_usb(request.as_ptr(), reply.as_mut_ptr()) };
                        if let Ok(n) = wire::encode_usb_access(&mut out, &reply) {
                            let _ = emit(&out[..n], true, true);
                        }
                    }
                    #[cfg(not(target_os = "none"))]
                    let _ = request;
                }
                Request::UsbLogRead(request) => {
                    #[cfg(target_os = "none")]
                    if !RECOVERY.load(Ordering::Acquire) && !unsafe { lp_update_pending() } {
                        // SAFETY: the parser requires exactly 24 bytes, copied synchronously.
                        unsafe { lp_logger_usb_read(request.as_ptr()) };
                    }
                    #[cfg(not(target_os = "none"))]
                    let _ = request;
                }
                Request::Enroll => {
                    unsafe { lp_platform_enroll() };
                    let status = ENROLL_DONE.wait().await;
                    let n = wire::encode_enrollment(&mut out, status).unwrap();
                    let _ = emit(&out[..n], true, true);
                }
                Request::Credentials { id, op, payload } => {
                    let mut body = [0; 196];
                    let status = if usb || unsafe { lp_update_pending() } || TX_POOL.has_leases() {
                        1
                    } else {
                        // Synchronous call on the executor. The C boundary checks owner, MITM and epoch.
                        unsafe {
                            lp_lab_credentials(
                                link_epoch,
                                op,
                                payload.as_ptr(),
                                payload.len(),
                                body.as_mut_ptr(),
                            )
                        }
                    };
                    decoder.clear_sensitive();
                    let n = wire::encode_credentials(&mut out, id, op, status, &body)
                        .expect("bounded credential reply");
                    origin.reply(&out[..n]);
                }
                Request::License { id, op, payload } => {
                    let mut body = [0; wire::ctg1::LICENSE_REPLY];
                    let status = if unsafe { lp_update_pending() } || TX_POOL.has_leases() {
                        wire::ctg1::CREDENTIAL_STATUS_SESSION
                    } else {
                        // Synchronous call on the executor. The C boundary checks
                        // session, owner, provisioning and the issuer signature.
                        unsafe {
                            lp_license(
                                usb,
                                link_epoch,
                                op,
                                payload.as_ptr(),
                                payload.len(),
                                body.as_mut_ptr(),
                            )
                        }
                    };
                    let n = wire::encode_license(&mut out, id, op, status, &body)
                        .expect("bounded licence reply");
                    origin.reply(&out[..n]);
                }
                Request::Discover { id } => {
                    let mut version = [0; 32];
                    // SAFETY: the C identity writer accepts exactly 32 bytes. All
                    // remaining functions read state synchronously without retaining pointers.
                    let facts = unsafe {
                        wire::Discovery {
                            profile: lp_platform_identity(version.as_mut_ptr()),
                            slot: lp_platform_slot(),
                            display: lp_platform_display(),
                            certificates: !usb && config::LAB_CREDENTIALS,
                            authenticated: !usb && lp_ble_credential_ready(link_epoch),
                            busy: lp_update_pending() || TX_POOL.has_leases(),
                            license: lp_license_provisioned(),
                        }
                    };
                    if let Ok(n) = wire::encode_radio_capabilities(
                        &mut out,
                        id,
                        facts,
                        !RECOVERY.load(Ordering::Acquire),
                    ) {
                        origin.reply(&out[..n]);
                    }
                }
                Request::DccDiagnostics { id, major, minor } => {
                    if config::LAB_DCC && !config::RX_ONLY {
                        let now_us = unsafe { esp_timer_get_time() };
                        let snapshot = dcc_telemetry::snapshot(now_us);
                        if let Ok(n) =
                            wire::encode_dcc_snapshot(&mut out, id, major, minor, snapshot)
                        {
                            origin.reply(&out[..n]);
                        }
                    }
                }
                Request::Identity { id } => {
                    let mut version = [0; 32];
                    let profile = unsafe { lp_platform_identity(version.as_mut_ptr()) };
                    let n = wire::encode_identity(&mut out, id, profile, &version).unwrap();
                    origin.reply(&out[..n]);
                }
                Request::Update {
                    id,
                    operation,
                    value,
                    data,
                } => {
                    // Both input tasks share one executor. The IDF updater
                    // binds the flash handle to one transport and session.
                    // Only these executor tasks change the TX pool. The lease
                    // remains live through the synchronous driver hand-off.
                    let status = if operation == 1 && TX_POOL.has_leases() {
                        wire::INVALID_STATE
                    } else {
                        unsafe {
                            lp_platform_update(
                                usb,
                                link_epoch,
                                operation,
                                value,
                                data.as_ptr(),
                                data.len(),
                            )
                        }
                    };
                    let n = wire::encode_update_result(&mut out, id, status).unwrap();
                    origin.reply(&out[..n]);
                }
                Request::CbrSample { sequence, busy_us } => {
                    if config::LAB_DCC && !config::DCC_CCA_CALIBRATED {
                        let now_us = unsafe { esp_timer_get_time() };
                        let _ = ingest_cbr_sample(
                            sequence,
                            busy_us,
                            chunk.received_us,
                            now_us,
                            wire::ctg1::DCC_SOURCE_EXTERNAL_USB as u8,
                        );
                    }
                }
                Request::Ignore => {}
            }
        }
        drop(chunk);
        if usb {
            unsafe { lp_platform_input_consumed() };
        }
        burst += 1;
        if burst == INPUT_BURST_BEFORE_YIELD {
            burst = 0;
            embassy_futures::yield_now().await;
        }
    }
}

/// Names the private task future, see `tasks::captures_future`.
pub(super) fn input_future(usb: bool) -> impl core::future::Future<Output = ()> + 'static {
    __input_task(usb)
}
