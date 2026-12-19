# Lanephase C5 firmware audit — 14 December 2026

> [!NOTE]
> **Dated record.** This audit reviewed candidate 0.7.1 at the baseline commit
> below. The findings table is kept current; the scope, measurements, board count
> and test counts describe that review and are not updated. Current boards are in
> [docs/BOARDS.md](../docs/BOARDS.md), current release checks in the
> [release acceptance](../docs/FIRMWARE_RELEASE_PLAN.md).

**Decision.** Keep the transmitter in isolated laboratory use. The C5 is a raw
capture and submission bridge. This review establishes neither ITS-station
conformance nor permission to operate on an ITS channel. No RF, provisioning,
flash, release or distribution operation was performed.

## Lab changes since the baseline

Version 0.21.0 adds an adaptive congestion-control gate, external USB channel
measurements, explicit host deferral feedback and an optional C5 counter probe.
See [counter characterization](CCA.md). The historical findings below describe
the original baseline. The RF and calibration evidence remains outstanding.

## Scope and evidence

Baseline: [Lanephase/firmware, a9a9048](https://github.com/Lanephase/firmware/tree/a9a9048cb5181b7ac29128a4eb216a5a00a04b91/firmware).
Local candidate: 0.7.1. The review covers CTG1, the Rust executor and C
ESP-IDF 6.1.1 radio adapter, the board/OTA boundary and the client
contract. Host-side message generation and the proprietary Espressif binary
implementation were outside this source review. No OTA key or ITS credential
was accessed. The standards below identify the editions and clauses inspected.

| Priority | Requirement and evidence | Disposition |
|---|---|---|
| Blocking | [EN 302 663 V1.3.1](https://www.etsi.org/deliver/etsi_en/302600_302699/302663/01.03.01_60/en_302663v010301p.pdf), §§4.2, 4.3.2 and 5. [TS 102 687 V1.2.1](https://www.etsi.org/deliver/etsi_ts/102600_102699/102687/01.02.01_60/ts_102687v010201p.pdf), §§4.3, 5.2–5.4. | **Open.** The current SDK adapter supplies frame metadata. A filtered packet counter omits energy and undecodable signals. It cannot establish channel busy ratio (CBR). A calibrated per-channel measurement, an access-layer DCC controller, a host feedback interface and measurements of actual occupancy are required. No fabricated zero-CBR value. See the comments on statistics in `main/platform.c` and on Wi-Fi startup in `main/radio.c`. |
| Blocking | [TS 103 097 V2.2.1](https://www.etsi.org/deliver/etsi_TS/103000_103099/103097/02.02.01_60/ts_103097v020201p.pdf), §§7.1.1, 7.1.3, 7.2.1, and the CAM/VAM service clauses below. | **Open.** The present BTP/GeoNetworking VAM profile requires signing at GeoNetworking. CAM under the ETSI trust model needs its corresponding signed security profile. The operator has no ITS PKI. Provision authorized credentials, enforce service permissions, validate chain, revocation, time and identity lifecycle, and qualify the security entity. BLE link encryption, CRC and OTA signatures provide no ITS message authorization. See `src/protocol.rs::parse_record`. |
| High | [TS 103 900 V2.2.1](https://www.etsi.org/deliver/etsi_ts/103900_103999/103900/02.02.01_60/ts_103900v020201p.pdf), §§6.1.3, 6.1.5, 6.2.1–2. | **Host dependency.** The firmware sees opaque payloads. The originating service owns mobility triggers, position confidence, timestamps and container inclusion. CTG1 lacks the original trigger clock and calibrated vehicle reference. Measure at the service and network handoff. The local queue limit below cannot prove the facilities generation requirement. See `src/tx_timing.rs::RecordClock` and `main/radio.c::radio_worker`. |
| High | [TS 103 300-3 V2.3.1](https://www.etsi.org/deliver/etsi_ts/103300_103399/10330003/02.03.01_60/ts_10330003v020301p.pdf), §§6.2, 6.4, 6.5, 7.3.4 and tables 16–17. | **Host dependency.** Qualify individual VRU state, redundancy mitigation, low-frequency container scheduling, reference-time accuracy and DCC interaction at the originating service. A bridge cannot infer those states from packet arrivals. Both short and long payloads must retain their exact request length. |
| High | PHY, RF and timebase evidence, EN 302 663 §§4.2 and 5. | **Partly addressed.** Reject intermediate nominal frequencies outside the five supported profile centers. The private 11p entry points plus 11a/BW20 descriptor do not establish actual channel bandwidth. Verify spectrum, transmitter power, timing, sensitivity, coexistence and independent reception on a shielded bench. Local RX timestamps roll over and are unsuitable as absolute ITS time. The private driver exposes submission status only. See `main/tx_custom.c` and `main/radio.c`. |

## Implemented controls

- **Bounded residence.** Timestamp each input chunk with the monotonic timer.
  Retain the first fragment time across BLE and USB fragmentation, reset at
  record/session boundaries, and reject expired jobs on admission, at dispatch
  and after waiting for the private driver mutex. The one-second bridge budget
  is a local policy. It excludes upstream buffering and cannot cancel data
  already handed to the driver. Timed-out requests return ESP_ERR_TIMEOUT.
- **Update exclusion.** Reject a new update while a TX lease is held, and
  reject submission during active or staged OTA. The single executor serializes
  both decisions. This does not claim that the RF pipeline is physically idle.
- **Optional receive-only build.** `LP_VARIANT=rx-only` selects
  `CONFIG_LP_RX_ONLY=y`. Both parsers reject TX with ESP_ERR_NOT_SUPPORTED,
  the worker and queue are omitted, and the private submission adapter is
  excluded from the build. BLE and USB remain active. This is separate from
  Secure Boot. Existing default and production profiles retain their lab
  bridge feature. Check the effective sdkconfig, particularly if reusing
  a build directory.
- **Discovery.** CTG1 query type 9 and reply type 10 identify the running
  app only. Replies retain the request ID, transport and BLE epoch. Profiles
  0 (development) and 2 (provisioned Secure Boot) use the first 12 lowercase
  hexadecimal characters of SHA-256 over the board name. A board digest is a
  compatibility label, never proof of device authenticity. Build configuration
  rejects conflicting names and checks the Waveshare display flag. A profile
  derived from build defaults cannot detect the physical board. A raw build
  without an identified board remains unqualified. Profile 0 cannot update.
- **Integration update (0.11.0).** Profile 1 uses the SHA-256 prefix of
  `open:<board-id>` and ESP-IDF software signature verification. Its signed
  initial installation and OTA payload are checked for byte equality. Hardware
  qualification remains outstanding.

## Verification

- Rust 1.88.0 passed 5 unit and 18 protocol tests in each mode. Formatting
  and Clippy with warnings as errors passed. The host suite passed 24 cases,
  including real C update logic with mocked ESP-IDF boundaries, board identity
  across all five boards, BLE and UI checks. The unrelated release-signing
  round-trip was excluded. No release key generation was performed.
- From the sibling application checkout, `bash FirmwareTests/bridge-check.sh "$FIRMWARE_CHECKOUT"`
  passed. Its Swift producer and decoder exchanged a profile-0 descriptor and
  four sample requests with the Rust parser and result encoder. Lengths were
  111, 111, 110 and 119 bytes. The mock driver reports synthetic success.
  No result in this test establishes link performance or radio delivery.
- Both partition CSVs specify equal slots of `0x1f0000` (2,031,616 bytes)
  at `0x20000` and `0x210000`. The table records the unsigned application
  binary, excluding bootloader, partition table and flash padding. Values
  apply only to the builds tested. Signed-image headroom must be remeasured.

| Waveshare C5 Touch 1.69, ESP-IDF 6.1.1 | Image | Free per slot | Descriptor |
|---|---:|---:|---|
| Development, profile 0 | `0x1ba560` (1,811,808 B) | `0x35aa0` (219,808 B, 10.82%) | `0.7.1@8af22ec5e464` |
| Receive-only, profile 0 | `0x1ba4c0` (1,811,648 B) | `0x35b40` (219,968 B, 10.83%) | `0.7.1@8af22ec5e464` |

Both applications were linked from this working tree inside isolated, offline
ESP-IDF 6.1.1 containers. Extraction of the application descriptor matched
the expected board digest. The receive-only image enabled its Kconfig option
and the ELF symbol check found neither the custom TX adapter nor its radio
worker. No factory or profile-1 binary was built in this audit.

## Remaining acceptance evidence

Record exact hardware revision, SDK and radio binary identifiers. Verify
OTA interruption, receiver identity after reboot, session loss and delayed
fragment handling using instrumented equipment. Obtain calibrated channel
measurements and an independent trusted receiver before evaluating the
end-to-end generation, congestion control and security profiles. Test signing
with an authorized test PKI. Keep actual field deployment and certification
separate from this software validation.

## Follow-up for developer firmware 0.8.0

The 0.7.1 measurements above describe the original audit candidate. The
subsequent developer build adds only a private certificate lifecycle self-test.
CryptoKit and a host build of the receiver's PSA implementation were tested
together with volatile storage. Checks included owner rejection, wrong keys,
modified ciphertext, altered certificates, expiry, fresh challenges, key rotation
and deletion. The host test does not exercise NimBLE, physical flash or eFuses.

The TS 102 941 and TS 103 097 findings remain open. There is no external
enrollment or authorization service, production permission validation, trust
list lifecycle, hardware key isolation or secured ITS signing in this change.
The records have no effect on the existing radio path or OTA policy.

## Storage follow-up for 0.9.0

The earlier 24 KiB partition layout and slot sizes above are historical.
The current [storage guide](README.md#storage-and-migration) covers the 128 KiB
NVS migration and application slot geometry. Qualification requires an actual
device test of low-space writes, bond persistence, reboot and rollback.
