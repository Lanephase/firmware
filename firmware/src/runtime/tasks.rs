//! Capture, statistics and transmit tasks.
use super::*;

const CAPTURE_BURST_BEFORE_YIELD: u8 = 4;

#[embassy_executor::task]
pub(super) async fn captures() {
    let mut out = [0; MAX_ENCODED];
    let mut seq = 0u32;
    let mut burst = 0u8;
    loop {
        let slot = CAPTURES.receive().await;
        let n = wire::encode_capture(
            &mut out,
            seq,
            config::FREQUENCY,
            slot.meta,
            &slot.bytes[..slot.len],
        )
        .expect("bounded capture");
        seq = seq.wrapping_add(1);
        drop(slot); // Return scarce Wi-Fi memory before handing off to transports.
        emit_capture(&out[..n]);
        unsafe { lp_platform_led() };
        burst += 1;
        if burst == CAPTURE_BURST_BEFORE_YIELD {
            burst = 0;
            embassy_futures::yield_now().await;
        }
    }
}

pub(super) fn rate_per_second(current: u32, previous: u32, sample_ms: u32) -> u32 {
    let delta = current.wrapping_sub(previous) as u64;
    ((delta * 1000) / u64::from(sample_ms.max(1))).min(u64::from(u32::MAX)) as u32
}

#[embassy_executor::task]
pub(super) async fn statistics() {
    let mut out = [0; 128];
    // The running image and device suffix cannot change before reboot.
    #[cfg(target_os = "none")]
    let mut presence = [0u8; 54];
    #[cfg(target_os = "none")]
    let mut presence_len = 0;
    let mut previous = PlatformStats::default();
    let mut fault_delay = 0u8;
    let mut previous_wifi = 0u32;
    let mut previous_capture = 0u32;
    loop {
        STATS_TICK.wait().await;
        #[cfg(target_os = "none")]
        {
            if presence_len == 0 {
                let mut suffix = [0; 2];
                let mut version = [0; 32];
                // SAFETY: both writers fill fixed-size stack buffers synchronously.
                let profile = unsafe { lp_platform_identity(version.as_mut_ptr()) };
                if version[0] != 0 && unsafe { lp_usb_suffix(suffix.as_mut_ptr()) } {
                    presence_len =
                        wire::encode_usb_presence(&mut presence, suffix, profile, &version)
                            .unwrap_or(0);
                }
            }
            if presence_len != 0 {
                let _ = emit(&presence[..presence_len], true, true);
            }
        }
        if fault_delay == 0 {
            let mut words = [0u32; 8];
            // SAFETY: the C function writes eight words synchronously.
            if unsafe { lp_platform_fault(words.as_mut_ptr()) } {
                if let Ok(n) = wire::encode_boot_fault(&mut out, words) {
                    let _ = emit(&out[..n], true, false);
                }
            }
            fault_delay = 5;
        }
        fault_delay -= 1;
        unsafe { lp_platform_update_expire() };
        let mut platform = PlatformStats::default();
        unsafe { lp_platform_stats(&mut platform) };
        let wifi = LP_WIFI_RX_PACKETS.load(Ordering::Relaxed);
        let capture = LP_CAPTURE_PACKETS.load(Ordering::Relaxed);
        let sample_ms = platform.uptime_ms.wrapping_sub(previous.uptime_ms).max(1);
        let stats = wire::Statistics {
            uptime_ms: platform.uptime_ms,
            sample_ms,
            wifi_rx_pps: rate_per_second(wifi, previous_wifi, sample_ms),
            capture_pps: rate_per_second(capture, previous_capture, sample_ms),
            usb_capture_tx_pps: rate_per_second(
                platform.usb_capture_packets_total,
                previous.usb_capture_packets_total,
                sample_ms,
            ),
            ble_capture_tx_pps: rate_per_second(
                platform.ble_capture_packets_total,
                previous.ble_capture_packets_total,
                sample_ms,
            ),
            usb_bytes_per_sec: rate_per_second(
                platform.usb_bytes_total,
                previous.usb_bytes_total,
                sample_ms,
            ),
            ble_bytes_per_sec: rate_per_second(
                platform.ble_bytes_total,
                previous.ble_bytes_total,
                sample_ms,
            ),
            ble_notifications_per_sec: rate_per_second(
                platform.ble_notifications_total,
                previous.ble_notifications_total,
                sample_ms,
            ),
            rx_no_buffer_total: LP_RX_NO_BUFFER.load(Ordering::Relaxed),
            rx_too_large_total: LP_RX_TOO_LARGE.load(Ordering::Relaxed),
            ble_input_drops_total: LP_BLE_INPUT_DROPS.load(Ordering::Relaxed),
            usb_output_drops_total: LP_USB_CAPTURE_DROPS.load(Ordering::Relaxed),
            ble_output_drops_total: LP_BLE_CAPTURE_DROPS.load(Ordering::Relaxed),
            usb_partial_write_drops_total: platform.usb_partial_drops_total,
            ble_notify_failures_total: platform.ble_notify_failures_total,
            wifi_rx_packets_total: wifi,
            capture_packets_total: capture,
            usb_capture_packets_total: platform.usb_capture_packets_total,
            ble_capture_packets_total: platform.ble_capture_packets_total,
            flags: platform.flags,
            usb_queue_depth: platform.usb_queue_depth.min(u16::MAX as u32) as u16,
            usb_queue_capacity: platform.usb_queue_capacity.min(u16::MAX as u32) as u16,
            ble_queue_depth: platform.ble_queue_depth.min(u16::MAX as u32) as u16,
            ble_queue_capacity: platform.ble_queue_capacity.min(u16::MAX as u32) as u16,
            ble_mtu: platform.ble_mtu.min(u16::MAX as u32) as u16,
            ble_conn_interval: platform.ble_conn_interval.min(u16::MAX as u32) as u16,
            ble_conn_latency: platform.ble_conn_latency.min(u16::MAX as u32) as u16,
            ble_supervision_timeout: platform.ble_supervision_timeout.min(u16::MAX as u32) as u16,
            ble_tx_phy: platform.ble_tx_phy.min(u8::MAX as u32) as u8,
            ble_rx_phy: platform.ble_rx_phy.min(u8::MAX as u32) as u8,
        };
        unsafe { lp_platform_ui_packets(stats.capture_pps) };
        previous = platform;
        previous_wifi = wifi;
        previous_capture = capture;
        if let Ok(n) = wire::encode_statistics(&mut out, stats) {
            let _ = emit(&out[..n], true, false);
        }
    }
}

#[embassy_executor::task]
pub(super) async fn transmit() {
    let mut out = [0; MAX_ENCODED];
    let mut sequence = 0u16;
    loop {
        let mut tx = TRANSMITS.receive().await;
        let report = config::LAB_DCC && wire::tx_report(tx.flags, &tx.bytes[..tx.len]);
        if report {
            // Compact report requests own the MAC sequence. The signed GN bytes stay intact.
            sequence = sequence.wrapping_add(16);
            tx.bytes[22..24].copy_from_slice(&sequence.to_le_bytes());
        }
        // The dedicated IDF radio worker may block on the Wi-Fi mutex. It holds
        // this pointer only until it signals completion. This task is never canceled.
        let (usb, epoch) = match tx.origin {
            Origin::Usb => (true, 0),
            Origin::Ble(epoch) => (false, epoch),
        };
        unsafe {
            lp_platform_tx(
                tx.bytes.as_ptr(),
                tx.len,
                tx.flags & wire::TX_SYSTEM_SEQUENCE != 0,
                report,
                usb,
                epoch,
                tx.expires_us,
            )
        };
        let (status, observation) = TX_DONE.wait().await;
        let n = wire::encode_tx_report(
            &mut out,
            tx.id,
            status,
            tx.len as u16,
            &tx.bytes[..tx.len],
            tx.flags,
            observation,
        )
        .expect("bounded TX result");
        tx.origin.reply(&out[..n]);
        if status == wire::OK {
            unsafe { lp_platform_led() }
        };
        drop(tx);
    }
}

// The task macro keeps the raw futures private. These name them for the arena
// bound in `lp_rs_task_storage_bytes` and for host tests that poll them.
pub(super) fn captures_future() -> impl core::future::Future<Output = ()> + 'static {
    __captures_task()
}
pub(super) fn statistics_future() -> impl core::future::Future<Output = ()> + 'static {
    __statistics_task()
}
pub(super) fn transmit_future() -> impl core::future::Future<Output = ()> + 'static {
    __transmit_task()
}
