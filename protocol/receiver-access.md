# Receiver access v1

The optional [wire vectors](receiver-access.json) describe a separate access
policy. Existing settings v1 and v2 layouts are unchanged. Clients must wait for
access status when this characteristic exists. Without it they may continue to
use the previous settings characteristics. With a PIN set, legacy clients cannot
read or write protected preferences. Receiving traffic remains independent.

## Policy

USB pairing starts enabled and PIN protection starts disabled. A factory reset
restores these defaults. Forgetting a Bluetooth owner does not clear USB or the
PIN. Disabling USB pairing revokes the Mac key. Re-enable locally or through
the authenticated BLE owner. One public key can be registered at a time.
The first Mac requires physical access and, if enabled, the PIN. A new Mac
cannot replace an existing key. Revocation is available in settings.

The receiver stores a random 16-byte salt and a 32-byte PBKDF2-HMAC-SHA256
verifier (10000 iterations) in NVS. A six-digit PIN is a convenience lock for
settings. It cannot protect against extraction of the flash contents. Failed
attempts are shared by all transports. Starting with failure three the delay
is 8 seconds, doubling to a maximum of 512 seconds. Restarting reapplies the
delay. Local and BLE unlocks last 60 seconds independently. Closing the menu
locks the display, and changing the connection epoch invalidates BLE access.
USB requires the current PIN on each authenticated operation when enabled.

## BLE

Owner-only encrypted characteristic 4C500005-F97F-4EF3-B519-4E6F805C4F7D.
Read four bytes containing version 1, status flags and little-endian UInt16
seconds to retry. Status bits 0–3 mean USB enabled, PIN enabled, Mac paired,
and settings accessible in this session. Writes have eight bytes. The first
byte selects unlock (1), update policy (2), or lock (3). The second byte is
zero except for policy updates. Bits 0–3 of the policy byte mean enable USB,
require PIN, revoke Mac, and replace PIN. The remaining six bytes are ASCII
digits for unlock or replacement, otherwise zero. Leading zeroes matter.

## USB

CTG1 types 22 and 23 are USB-only with an eight-byte header and the usual CRC
and COBS framing. The request body is 185 bytes. Offsets are zero-based.

| Offset | Bytes | Field |
|---|---:|---|
| 0 | 1 | Version 1 |
| 1 | 1 | Hello 0, pair 1, read 2, preferences 3, access policy 4, revoke 5 |
| 2 | 32 | Single-use challenge from hello, valid for 15 seconds |
| 34 | 65 | Uncompressed SEC1 P-256 client public key |
| 99 | 6 | Current PIN when required |
| 105 | 16 | Arguments padded with zeroes |
| 121 | 64 | Raw P-256 ECDSA r and s over SHA-256 of bytes 0 through 120 |

Hello uses zeroes after the opcode. A new hello supersedes the previous
challenge. Op 3 takes a length byte and a v1 or v2 preferences write with
command zero. Op 4 takes the seven BLE policy bytes following the command.
Unused fields are zero. The reply body is 84 bytes with version, opcode,
result (0 success, 1 denied, 2 PIN required or delayed), status flags,
UInt16LE retry seconds, challenge or echo at 6, two receiver suffix bytes at
38, optional 42-byte settings v2 at 40 and two reserved bytes. The USB client
checks both the suffix and the echoed challenge.

Use a trusted direct cable. USB authenticates the client to the receiver.
It does not authenticate the receiver to the Mac or encrypt the cable.
Do not log requests containing PINs. The switch governs this access protocol
and legacy USB-initiated BLE enrollment. Legacy enrollment is blocked while
a PIN or Mac key is registered. USB telemetry, flashing, and existing
token-authorized capture downloads are separate protocols.

## USB presence v1

The running firmware emits an unrequested CTG1 type 24 record on USB at each
one-second statistics tick, including when USB pairing is disabled or PIN
protection is active. The 48-byte header contains version 1 at offset 8, the
two raw LP suffix bytes in display order at 9–10, zero at 11, the existing
identity profile at 12, three reserved zero bytes, and the running 32-byte
version descriptor at 16. Standard CRC32 and COBS follow. The model comes
from the board hash in the descriptor and the local board catalog. The
record contains no PIN, challenge, client key or pairing state. It is
informational only and must never authorize writes or firmware selection.
An absent record can mean older firmware, a busy port, bootloader mode or
unavailable USB. The original identity query remains supported.
