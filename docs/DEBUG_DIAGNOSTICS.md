# Firmware statistics

## Interpreting the counters

The capture path has three useful stages:

1. `Wi-Fi RX` — eligible 802.11 frames received by the firmware after the configured receive filters.
2. `Accepted captures` — frames that obtained an RX pool slot and entered the Embassy capture queue.
3. `USB capture TX` / `BLE capture TX` — capture records successfully written/notified by the corresponding transport worker.

The CTG capture sequence number is assigned after stage 2, immediately before the record is handed to the transports.
Therefore:

- `Wi-Fi RX > Accepted captures` together with `RX pool exhausted` increasing means loss happened **before sequence assignment**. **Stream gaps can remain zero** in this case.
- If `BLE capture drops` increases, the BLE output queue rejected capture records. Clients should also observe capture sequence gaps for those records. If `Accepted captures` temporarily exceeds `BLE capture TX` without drops while the BLE queue grows, the difference is backlog rather than loss.
- If `USB capture drops` increases, the USB output queue rejected capture records. `USB partial writes` instead identifies records that were queued but could not be written completely.
- A growing BLE queue with lower `BLE stream` / notification rate indicates transport backpressure even before it becomes packet loss.
- `BLE notify failures` counts notifications that could not ultimately be submitted to NimBLE; `USB partial writes` counts records whose USB write failed after starting.

## CTG1 statistics record

Firmware emits CTG1 frame type `6` once per second. It is a diagnostic/control record, not an over-the-air packet and should be excluded from PCAP captures.

The decoded record has a fixed 112-byte header followed by the normal CTG1 CRC-32. Multi-byte fields are little-endian.

| Offset | Type | Field |
|---:|---|---|
| 8 | u32 | uptime ms |
| 12 | u32 | sample period ms |
| 16 | u32 | Wi-Fi RX packets/s |
| 20 | u32 | accepted captures/s |
| 24 | u32 | USB capture records successfully written/s |
| 28 | u32 | BLE capture records successfully notified/s |
| 32 | u32 | successfully written USB stream bytes/s |
| 36 | u32 | successfully submitted BLE notification bytes/s |
| 40 | u32 | BLE notifications/s |
| 44 | u32 | RX pool exhausted total |
| 48 | u32 | oversized RX total |
| 52 | u32 | BLE input drops total |
| 56 | u32 | USB capture-output drops total |
| 60 | u32 | BLE capture-output drops total |
| 64 | u32 | USB partial-write drops total |
| 68 | u32 | BLE notification failures total |
| 72 | u32 | Wi-Fi RX total |
| 76 | u32 | accepted captures total |
| 80 | u32 | USB capture records successfully written total |
| 84 | u32 | BLE capture records successfully notified total |
| 88 | u32 | link flags |
| 92 | u16 | USB output queue depth |
| 94 | u16 | USB output queue capacity |
| 96 | u16 | BLE output queue depth |
| 98 | u16 | BLE output queue capacity |
| 100 | u16 | BLE ATT MTU |
| 102 | u16 | BLE connection interval in 1.25 ms units |
| 104 | u16 | BLE peripheral latency |
| 106 | u16 | BLE supervision timeout in 10 ms units |
| 108 | u8 | BLE TX PHY |
| 109 | u8 | BLE RX PHY |

Link flag bits are USB connected (`0x01`), BLE connected (`0x02`), BLE notifications enabled (`0x04`) and BLE link secured (`0x08`). PHY values follow the controller/NimBLE values: 1 = LE 1M, 2 = LE 2M, 3 = LE Coded.

The 1 Hz timer only signals the Embassy statistics task; encoding and transport submission never run in the ESP timer callback.

## Host scripts

The scripts in `firmware/scripts/` share the CTG1 framing in `ctg1.py`, which
reads frame types and header lengths from `protocol/ctg1/schema.json`.

| Script | Purpose |
| --- | --- |
| `monitor_stats.py PORT` | Prints the statistics record above; optionally submits a PCAP packet repeatedly (`--tx-pcap`). |
| `receive_trace.py PORT DIR` | Read-only capture into `DIR/rx.pcap` (radiotap-free 802.11, link type 105) and `DIR/rx.csv` with sequence, device time, channel, RSSI and capture state. It never sends a command and reports bad, foreign and discontinuous records. |
| `update_usb.py`, `update_ble.py` | Stage a signed application, see [PRODUCTION.md](../firmware/PRODUCTION.md). |
| `dcc_sample_bridge.py` | Forwards external busy-time samples to a Lab receiver, see [LAB.md](../firmware/LAB.md). |
| `cca_probe.py` | Decodes and fits CCA diagnostics, see [CCA.md](../firmware/CCA.md). |

## Boot fault record

CTG1 type 19 is optional, 40 bytes before CRC. After a fault the statistics task
repeats this record every five ticks over USB and BLE. Eight little-endian u32
fields follow the prefix: recovery active (0/1), step, ESP error, free internal
8-bit RAM, largest block, minimum free RAM, Rust source line, saturating count.
The last fault is retained across warm resets when RTC memory survives. Power-on
clears it. A checksum and a commit marker reject partial records. No NVS writes,
panic strings, stack data or credentials are sent. Panic records omit heap metrics.

Steps 1–3 are event loop, NVS and settings. Steps 4–11 are USB install, LED,
antenna, statistics timer, USB tasks, radio worker, BLE, timer start. Steps 12–14
are Wi-Fi, CCA and OTA confirmation. Step 255 indicates a Rust panic.

Pending OTA failure requests rollback before recovery. With healthy control
transports, late startup failures keep the executor alive for signed updates and
reject radio traffic. Earlier failures require ROM/USB service. A historical
report (recovery=0) does not imply the running image is faulty.
