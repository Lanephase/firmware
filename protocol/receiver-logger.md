# Receiver clock and capture service v1

The optional characteristic `4C500004-F97F-4EF3-B519-4E6F805C4F7D` belongs to the existing BLE service. Discover it after connecting. Only a bonded, encrypted owner with notifications enabled may use it. It is independent of CTG1, OTA and settings v1. Older clients may ignore it. The signed board contract describes RTC, SD and file limits. Current status determines availability.

A write with response contains version 1, opcode, transaction u16 and the payload. Read back the same four bytes plus a status byte and optional payload. All integers are little endian. Serialize operations. A pending reply (1) requires a new read, not another write. Other statuses are success (0), malformed (2) and unavailable (3). Long reads return a stable snapshot up to 480 bytes. Requests are at most 20 bytes. A disconnect invalidates the response. See [cross-language payload vectors](receiver-logger.json).

| Opcode | Request | Successful reply |
|---|---|---|
| 1 | Empty | Status at write arrival |
| 2 | UTC Unix milliseconds u48, estimated error ms u16, current zone minutes i16, next transition Unix seconds u32 or zero, next zone minutes i16 | Status |
| 3 | Flags u8 (1 offline RAM, 2 SD autostart, 4 rotate oldest), segment MiB u8, maximum files u8, duration minutes u16 (0 unlimited) | Status |
| 4 / 5 | Empty | Start / stop, then status |
| 6 | First slot u8 (0 or 50) | Up to 50 nonempty pairs of ID u32 and size u32. Slot 0 is RAM, slots 1 through 64 are files |
| 7 | ID u32, byte offset u32, length u16 (1–475) | Exactly the requested bytes |
| 8 | ID u32 | SHA-256 of the completed file |
| 9 | ID u32 | Empty. Permanently delete that recording or acknowledge the frozen buffer |

Status payload offsets, excluding the five-byte header:

| Byte | Field |
|---|---|
| 0 | Bits 0–6 respectively indicate mounted SD, flash available, recording, storage fault, RTC write fault, RTC hardware, SD slot |
| 1 | Clock source 0 unknown, 1 RTC, 2 BLE |
| 2–6 | Policy in opcode 3 layout |
| 7–10 | Zone i16 and initial uncertainty u16, unknown 65535 |
| 11–14 | Seconds since sync u32, unknown 0xffffffff |
| 15–30 | UTC microseconds u64 (0 unknown), monotonic uptime microseconds u64 |
| 31–54 | Six u32 values for packet count, captured block bytes, drops, free KiB, elapsed seconds and buffer capacity bytes |

The app samples three round trips and uses half of the shortest round trip as a latency estimate. This is not a guaranteed error bound. The clock is for display and capture timestamps only. It never authorizes credentials or resets the monotonic timer. Timezone and one upcoming transition survive restart. UTC survives power loss only with a working backed-up RTC. Never infer a current time from the last saved synchronization.

Each capture fixes a UTC or relative origin at the start. A section comment identifies Lanephase:UTC or Lanephase:relative. Relative recordings remain approximate even after a later sync. The high bit of a file ID denotes a RAM snapshot. Read closed files only, validate the entire hash and import before acknowledging RAM. An SD rotation can invalidate a download. Restart from the file list if an ID disappears. A hash checks transferred bytes, not the authenticity of the radio messages.

## Optional RAM capture extension, version 1

Probe opcode 1 with the single selector byte 1 once per connection. A legacy
receiver replies INVALID. Fall back to the original empty request and hide
manual RAM controls. Unextended status, clock, start, stop and policy replies
keep their original 55-byte payload. New clients refresh extended status after
a legacy operation. The transport, owner check, quotas and clock rules are unchanged.

| Opcode | Request | Successful reply |
|---|---|---|
| 1 | Selector u8 = 1 | Extended status |
| 3 | Original five policy bytes plus stop-on-full u8 (0 overwrite oldest complete blocks, 1 stop) | Extended status |
| 12 | Empty | Start manual RAM recording, extended status |

Extended status adds five bytes. Offset 55 contains flags (1 stop on full,
2 actively recording to RAM, 4 manual RAM session or snapshot, 8 frozen).
Offsets 56–59 contain occupied bytes including the PCAPNG prefix, little
endian. Capacity at offset 51 includes this prefix. A zero capacity disables
RAM capture. The original recording flag includes a running manual RAM
session. Packet and byte counters are cumulative, including evicted packets.
Use occupied bytes for the fill level. Offline capture, SD rotation and
stop-on-full are independent settings. Legacy policy writes preserve the
RAM overflow setting in the previously reserved NVS byte.

Stop with opcode 5. Manual RAM capture continues across reconnects. Offline
capture is opt-in and only runs while disconnected, with no active recording
or pending RAM file. It freezes on reconnect. Both modes honor the duration
and overflow policy. The timer starts on manual start or the first offline
packet respectively. An empty stop creates no file. Download frozen data
through the existing list/read/hash or USB flow and acknowledge only after
successful import. Automatic import is for offline files only.

## Optional USB download

Bit 7 of the first status byte advertises USB download. Older receivers keep
it clear. BLE remains the authenticated control channel. The Mac opens the
selected serial port without entering ROM download mode and writes opcode 10
over BLE with the file ID (u32). The 50-byte payload of a successful reply is
SHA-256 (32 bytes), a random 16-byte bearer token and the negotiated maximum
block size (u16, up to 2048). Opcode 11 has no payload and closes the grant.
One grant applies to one completed file and one BLE connection epoch. Another
open replaces it. Disconnect, deletion and ten seconds of inactivity revoke it.

The USB stream multiplexes captures and CTG1 records with the existing COBS
framing and CRC32. Offsets below refer to the unencoded record.

| Type | Header bytes | Fields starting at offset 8 | Body |
|---|---|---|---|
| 20 | 32 | request ID u32, file offset u32, token[16] | none |
| 21 | 16 | echoed ID u32, echoed offset u32 | file bytes up to the negotiated limit |

USB requests cannot select a different file or issue storage commands. Invalid
grants receive no reply. A zero-byte response reports an unavailable file.
Read one block at a time and retry the same offset after a timeout. Ignore
unrelated records and reject incorrect lengths. Check the entire file against
the BLE digest before import. The USB stream is not encrypted. Use a trusted
direct cable and do not persist serial traces containing tokens. The fixture
includes the leading resynchronization zero on the host request.
