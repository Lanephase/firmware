# CTG1 receiver contract

The [schema](schema.json) and [board catalog](../../firmware/images.json) describe
the wire contract independently of app, firmware and index versions.
After an intentional change run `python3 protocol/ctg1/generate.py` from the repository root.
Commit all generated files together and run `bash protocol/ctg1/check.sh`.
The 16 lines of vectors.hex are fixed COBS records in type order including the trailing
delimiter. They are independent of the generator. Update them only for a reviewed wire change.
The public tests require Python 3, Rust and Swift 6 (no platform frameworks).
The private client tests pin this source by commit and digest and include an older Rust parser.

Profile 0 is development. Since firmware 0.11.0 profile 1 uses software-verified signed OTA with the board hash derived from `open:<board-id>` (Community) or `lab:<board-id>` (Lab).
Profile 2 requires Secure Boot. Profiles 1 and 2 can advertise OTA. Neither exposes development credentials.
The layout identifies the OTA and NVS geometry. Pair it with the security profile
to distinguish production and development partition tables. Slot size describes physical
capacity even when the session cannot write. Only the allowed mask grants access on the client.
Use [the release checklist](../../docs/FIRMWARE_RELEASE_PLAN.md) for physical qualification.

## Existing framing

Keep the four ASCII bytes CTG1, frame version 1, type byte and little-endian
16-bit header length. The header length includes these eight bytes. The
trailing little-endian CRC32 covers header and payload. COBS encode the
result, then append a zero delimiter. A receiver must tolerate empty
delimiters, arbitrary BLE fragment boundaries, multiple records per write
and concurrent capture/statistics records. A CRC is not authentication.

Keep types 1–14 unchanged. In particular identity request 9 and response 10,
statistics type 6, and the 40-byte capabilities reply remain byte-compatible.
A board hash identifies a profile. It does not
prove authenticity or grant permissions. No sender may infer write support
from a board name, firmware version or identity profile alone.

Bad CRC and size errors return the original ESP-IDF error codes. Unknown types
and malformed COBS records are ignored. The capture sequence wraps as a UInt32.
Receive timestamps keep the Wi-Fi timestamp semantics, including the hardware
counter's rollover, and are not Unix time. Overlong input is discarded through
its delimiter, and a failed BLE chunk is never spliced into a valid request.

## Identity, types 9 and 10

Type 9 is a 12-byte read-only query with the request ID at offset 8. Type 10
returns a 48-byte header with the same ID, the receiver profile byte at offset
12, three reserved zeros and a 32-byte zero-padded ASCII descriptor of the
running image. Board-aware builds use `version@boardDigest`. The descriptor
does not attest the physical board.

## TX request and result, types 2 and 3

Type 2 has a 16-byte header. The request ID (UInt32 at offset 8), packet length
(UInt16 at 12) and flags (UInt16 at 14) precede the packet. Bit 0 selects system
sequencing. Bit 1 (0x0002) suppresses the echo of a successful request. Bit 2
requests the negotiated compact [Lab TX report](#lab-unicast-tx-report).
Clients that request compact results must also accept full echoes from older
receivers.

Type 3 keeps its 20-byte header with the ID (UInt32 at 8), status (Int32 at 12),
original length (UInt16 at 16) and two bytes at 18–19 reserved for the optional
report. Only successful results without bit 1 carry the packet. Compact and
error results occupy 24 decoded bytes with CRC, 26 with COBS and terminator and
27 with the BLE resync delimiter. Subscribe before writing over BLE.
Unsubscribing invalidates the session, including incomplete input, pending
replies and jobs still awaiting dispatch. Use distinct IDs for outstanding
requests. Status `0x0DCC0000 | waitMilliseconds` is a DCC deferral; see the
[Lab guide](../../firmware/LAB.md#dcc-gate-and-external-samples). A status of
zero means the driver accepted the frame, not that it was received.

## Lab identity, types 11 and 12

Request type 11 and reply type 12 use a 16-byte header. Bytes 8–11 hold the
transaction ID. Bytes 12–15 hold the operation, version 1, status (zero in
requests) and zero. USB rejects these requests. A reply always has a 196-byte
body, zeroed when the operation fails. A successful body starts with flags for
presence, authenticated owner, Secure Boot, flash encryption and issued records
(after unlock), followed by the public output and zero padding. The request
lengths per operation are `credentialLengths` in the [schema](schema.json).

| Op | Request after header | Output after flags |
| --- | --- | --- |
| 0 Status | empty | empty |
| 1 Create | wrapping key + authority public key | public keys |
| 2 Read | wrapping key | public keys |
| 3 Install | wrapping key + records + owner time | public keys |
| 4 Prove | wrapping key + owner time + 32 random bytes | two raw 64-byte signatures |
| 5 Certificates | wrapping key | records |
| 6 Remove | wrapping key | empty |
| 7 Rotate ticket | wrapping key | public keys, records invalidated |

Public keys are X9.63 uncompressed P-256 points in device, ticket, authority
order. Times are UInt64 Unix seconds. Records hold the issue time, enrollment
expiry (at most 30 days), ticket expiry (at most 24 hours) and two raw P-256
signatures. The security model is described in the
[Lab guide](../../firmware/LAB.md#developer-lab-identity).

## Lab diagnostics records, types 0x40 and 0x41

Type `0x40` is an external channel-busy sample, accepted over USB by Lab
builds only. Its 16-byte header carries a UInt32 sequence number at offset 8
and the busy time in microseconds (UInt32 at offset 12) for the preceding
100 ms window, from 0 through 100,000.

Type `0x41` is the experimental raw CCA probe record from [CCA.md](../../firmware/CCA.md).
It is sent over USB only, can contain a device identifier and is never an
admitted DCC sample.

Type 6 statistics are described in [DEBUG_DIAGNOSTICS.md](../../docs/DEBUG_DIAGNOSTICS.md).

## Read-only discovery, contract 1.1

After identity, send type 13 once per connected session. Type 14 replies
use the same transport and session. The request has a 12-byte header with
a UInt32 request ID at offset 8 and no payload. The reply has a 40-byte
header and no payload. Offsets refer to decoded bytes before the CRC.

| Offset | Type | Field |
| ---: | --- | --- |
| 8 | UInt32 | Echoed request ID |
| 12 | UInt16 | Contract major, initially 1 |
| 14 | UInt16 | Highest supported minor, now 1 |
| 16 | UInt32 | Compiled features available on the selected board and transport |
| 20 | UInt32 | Features allowed in this session, a subset of compiled features |
| 24 | UInt16 | Maximum capture payload in bytes |
| 26 | UInt16 | Maximum OTA chunk in bytes, zero when unavailable |
| 28 | UInt32 | Inactive OTA slot size in bytes, zero when unavailable |
| 32 | UInt32 | Versioned layout ID from the board catalog, zero if unknown |
| 36 | UInt8 | Security profile matching identity |
| 37 | UInt8 | Reserved, zero |
| 38 | UInt16 | Reserved, zero |

Feature bits 0–5 represent capture, statistics, lab submission, lab
certificates, signed OTA and display respectively. Bit 6 advertises read-only
DCC diagnostics on Lab builds. Bits 7 and 8 describe [unicast TX reports](#lab-unicast-tx-report).
Bit 9 (contract 1.2) means an issuer key for [signed licences](#signed-licence-types-17-and-18) is provisioned. Unknown bits must never
enable a feature. RX-only builds must clear bit 2 in both masks. The authority
for each operation remains in the firmware, including all existing owner,
pairing, update and profile checks. Never add authorization based solely on
the capability mask. No capability identifies a purchase; bit 9 only says that
the receiver can hold a signed licence.

Use a separate discovery timeout. A legacy timeout must not trigger the OTA
timeout path or disconnect a working receiver. Bind the response to the
current connection generation, identity and request ID. Never reuse
capabilities after reconnect, reboot, an ownership change or an update.

| Observation | Required client behaviour |
| --- | --- |
| Known CTG1 identity, no valid capability reply within two seconds | Legacy read-only capture if already supported. Explain unavailable controls. |
| Unknown framing or incompatible contract major | Stop protocol operations and offer compatibility guidance. No automatic flash. |
| Compatible major, newer minor | Use only the intersection of understood, advertised and permitted features. |
| Malformed or contradictory reply | Disable writes, report the reason and require fresh discovery. |
| Missing/mismatched model, layout, signing profile or image size | Block the update before any write. |
| Disconnect during a write | Mark outcome unknown. Reconnect and query state. Never replay a mutation automatically. |

Only optional additions with a disabled default may increment minor. A change
to existing offsets, units, meaning or required behaviour needs a new major.
Keep discovery stable across majors. A future extension needing a different
discovery format must use a separate message type.

## Read-only Lab DCC snapshot, contract 1.1

Request type 15 is a read-only query on USB or BLE. It is available only when
discovery advertises feature bit 6. The 16-byte request header carries the
correlation ID at offset 8, DCC major 1 at offset 12 and minor 1 at offset 14.
It has no payload and the exact decoded record length is 20 bytes, including
CRC. The firmware echoes the ID in type 16 on the same transport and session.
Requests for another major or minor receive status 1. The endpoint does not
change the gate, measurement sequence, queues, counters or radio settings.
Clients must ignore the snapshot fields whenever status is nonzero.

Type 16 has a 92-byte header and an exact decoded record length of 96 bytes.
The UInt16 snapshot length at offset 16 is 72 bytes. Every multibyte value is
little-endian. The normal CTG1 CRC32 covers the header, payload and reserved
bytes. Offsets below refer to decoded bytes before the trailing CRC.

| Offset | Type | Field and units |
| ---: | --- | --- |
| 8 | UInt32 | Echoed request ID |
| 12 | UInt16 | DCC contract major, 1 |
| 14 | UInt16 | DCC contract minor, 1 |
| 16 | UInt16 | Snapshot payload length, 72 bytes |
| 18 | UInt8 | Status, 0 success or 1 unsupported version |
| 19 | UInt8 | Reserved, zero |
| 20 | UInt32 | Uptime in milliseconds since boot, saturating at UInt32 max |
| 24 | UInt8 | Measurement source, 0 unavailable, 1 external USB, 2 calibrated onboard CCA |
| 25 | UInt8 | Measurement validity, 0 unavailable, 1 fresh, 2 stale |
| 26 | UInt8 | Fallback reason, 0 none, 1 no sample, 2 stale, 3 waiting for pair, 4 sequence or timing gap |
| 27 | UInt8 | Last sample result, 0 none, 1 accepted, 2 invalid, 3 stale, 4 out of order, 5 too soon |
| 28 | UInt32 | Sequence of the last accepted sample; meaningful when validity is not unavailable |
| 32 | UInt32 | Age of that sample in microseconds, UInt32 max when unavailable |
| 36 | UInt32 | Measurement window in microseconds, 100000 |
| 40 | UInt32 | Busy time of the last accepted sample in microseconds, UInt32 max when unavailable |
| 44 | UInt32 | Filtered CBR in parts per million, UInt32 max until a pair has updated the filter |
| 48 | UInt32 | Controller δ duty parameter in parts per million, from 600 to 30000 |
| 52 | UInt32 | Remaining closed-gate delay in microseconds |
| 56 | UInt32 | Estimated airtime of the most recently admitted packet in microseconds |
| 60 | UInt16 | Current one-entry radio queue depth |
| 62 | UInt16 | Radio queue capacity |
| 64 | UInt16 | Since-boot radio queue high-water mark |
| 66 | UInt16 | Reserved, zero |
| 68 | UInt32 | Packets admitted by the DCC gate since boot |
| 72 | UInt32 | DCC gate deferrals since boot |
| 76 | UInt32 | Radio-worker deadline timeouts since boot |
| 80 | UInt32 | Radio adapter failures after queue dispatch since boot |
| 84 | UInt32 | Rejected measurement samples since boot |
| 88 | UInt32 | Measurement flags, bit 0 means the separate raw CCA probe is enabled |

The filtered CBR is populated after an accepted consecutive pair. A sample
with zero busy microseconds is a valid idle measurement. No sample uses the
explicit UInt32 max sentinels for sequence, age and busy time, and validity 0.
The fallback reason reports why the controller currently uses its restrictive
setting. An accepted sequence gap leaves a valid latest sample while requiring
a new consecutive pair before adaptive updates resume. A rejected stale or
out-of-order sample changes only the last-result and rejected-count telemetry.

Source 1 represents externally supplied USB measurements. Source 2 represents
the calibrated on-board estimate. The separately configured experimental
type `0x41` raw CCA record remains USB-only and can contain a device identifier.
It is not an admitted sample and is never copied into this response. The DCC
snapshot contains no device identifier. Measurement flag bit 0 reports that
the separate raw probe is enabled without returning its device-specific data.

The snapshot combines Rust gate state and C radio-queue outcomes through a
single atomic sequence. Reads do not take the gate mutex or block the radio
worker. The counters are UInt32 values that wrap modulo 2^32 and reset at
reboot. Uptime resets at reboot and saturates rather than wrapping. The host
should start a new counter epoch when uptime decreases. Sample sequence is
source-provided and uses modulo-2^32 ordering. A query neither accepts a sample
nor refreshes sample age; age is computed from the monotonic firmware timer at
the time of the query.

## Signed licence, types 17 and 18

Contract 1.2 adds an optional licence record. Request type 17 and reply type 18
use a 16-byte header: transaction ID (UInt32 at 8), operation, version 1,
status (zero in requests) and zero at 12–15. Both USB and BLE carry them.
Status values are `credentialStatus`. The reply body is always 520 bytes and is
zeroed when the status is not ok.

| Offset in body | Field |
| ---: | --- |
| 0 | Flags: provisioned 1, device key 2, licensed 4, Secure Boot 8, flash encryption 16, NVS encryption 32 |
| 1 | Reserved, zero |
| 2 | UInt16 JSON length, zero without a valid licence |
| 4 | Device point, 65 bytes X9.63 uncompressed P-256 |
| 69 | Signature, 64 bytes raw r‖s |
| 133 | JSON, up to 384 bytes, then zero padding |

| Op | Request payload | Who | Result |
| --- | --- | --- | --- |
| 0 Status | empty | USB or secured BLE session | Flags and JSON length only |
| 1 Read | empty | USB or secured BLE session | Device point and the licence; creates the device key on first use |
| 2 Install | signature + JSON (66–448 bytes) | USB or secured BLE session | Stored after verification, then as Read |
| 3 Prove | 32 random bytes | USB or secured BLE session | Device point and a proof signature in the signature field |
| 4 Remove | empty | USB or authenticated owner | Licence erased |
| 5 Provision | issuer point, 65 bytes | USB only, once | Issuer key stored |

Every operation except Status and Provision answers `unsupported` until the
issuer key is provisioned. The issuer key is never replaced over the protocol
and the device key never leaves the receiver. Signatures are ECDSA P-256 with
SHA-256 over domain-separated transcripts, where `H` is SHA-256:

    licence = "Lanephase-License-v1" || "L" || H(device point) || JSON
    proof   = "Lanephase-License-v1" || "P" || H(device point) || challenge

The JSON is one object without insignificant whitespace, stored and returned
byte for byte. The receiver checks the signature and the minified form and never
interprets fields. Their meaning (schema `license.version`, feature names
`license.features`) is defined in [LICENSING.md](../../docs/LICENSING.md#licence-object-schema-1). A licence counts only while it verifies under the stored
issuer and device keys. Status and the licensed flag are hints. A client
unlocks nothing on them: it verifies the record against its own copy of the
issuer key, compares the device point and checks a proof over a fresh random
challenge. Without Secure Boot, flash encryption and NVS encryption, anyone
with physical access can read the device key or replace the issuer key. See
the [licensing guide](../../docs/LICENSING.md).

## Lab unicast TX report

Firmware 0.23.0 adds an optional type 2/type 3 extension. Require a recognized
signed Lab board, profile 1, and both allowed features 0x04 and 0x80. The
ordinary compact flags remain 3. Use exactly 6 for a probed private Lab
unicast. The worker assigns the 12-bit MAC sequence in the leased buffer.
The Wi-Fi task matches the STA interface, both MACs and header bytes 4–23
against the single active observation. The worker waits up to 30 ms after
driver submission, subject to task scheduling. A DCC deferral, rejection or
expired job has no observation. The result remains a 24-byte decoded record
including CRC with the original ID, status and length.

| Offset | Meaning |
| --- | --- |
| 18 | 0 absent, 1 unknown, 2 raw driver success, 3 raw driver failure, 4 confirmed MAC ACK, 5 missing MAC ACK |
| 19 | Milliseconds from arming through callback, saturated at 255. Zero if unavailable |

Status must be zero for an observation. Results 4 and 5 require the additional
allowed feature 0x100. This build never advertises it. Do not equate the raw
status with a link ACK, infer a negative result from silence or retry an
uncorrelated submission. Non-report requests and all errors retain zero bytes
at offsets 18–19. The receiver never sends an extra CTG1 record. The signed
software receipt is a separate one-hop radio packet handled by the host.

## USB pairing and settings protection

[Receiver access v1](../receiver-access.md) allows a Mac to pair over USB independently
of Bluetooth. USB pairing is on by default. The optional six-digit settings
PIN is off by default. Turning off pairing also removes the registered Mac.
