# CTG1 receiver contract

The [schema](schema.json) and [board catalog](../../firmware/images.json) describe
the wire contract independently of app, firmware and index versions.
After an intentional change run `python3 protocol/ctg1/generate.py` from the repository root.
Commit all generated files together and run `bash protocol/ctg1/check.sh`.
The 14 lines of vectors.hex are fixed COBS records in type order including the trailing
delimiter. They are independent of the generator. Update them only for a reviewed wire change.
The public tests require Python 3, Rust and Swift 6, without Apple frameworks.
The private app tests pin this source by commit and digest and include an older Rust parser.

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

Keep types 1–12 unchanged. In particular identity request 9 and response 10
remain byte-compatible. A board hash identifies a profile. It does not
prove authenticity or grant permissions. No sender may infer write support
from a board name, firmware version or identity profile alone.

## Read-only discovery, contract 1.0

After identity, send type 13 once per connected session. Type 14 replies
use the same transport and session. The request has a 12-byte header with
a UInt32 request ID at offset 8 and no payload. The reply has a 40-byte
header and no payload. Offsets refer to decoded bytes before the CRC.

| Offset | Type | Field |
| ---: | --- | --- |
| 8 | UInt32 | Echoed request ID |
| 12 | UInt16 | Contract major, initially 1 |
| 14 | UInt16 | Highest supported minor, initially 0 |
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
certificates, signed OTA and display respectively. Unknown bits must never
enable a feature. RX-only builds must clear bit 2 in both masks. The authority
for each operation remains in the firmware, including all existing owner,
pairing, update and profile checks. Never add authorization based solely on
the capability mask. No capability identifies an Apple purchase.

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
