# Lab transmission and diagnostics

This page describes how Lab firmware behaves. The byte layouts are in the
[CTG1 contract](../protocol/ctg1/README.md). Outstanding trust and RF evidence
is tracked in the [ETSI audit](ETSI-AUDIT.md). The optional experimental counter
probe is described in [CCA measurement](CCA.md).

Only the `lab` variant is a signed Lab receiver. Every board in the catalog
offers it. Official signing is limited to boards enabled for release.
The `development` variant also accepts TX requests for bench work. The
`rx-only` variant omits the private C-ITS TX adapter and rejects TX requests on
both transports. Build it in its own directory and check `CONFIG_LP_RX_ONLY=y`.
This setting is independent of Secure Boot.

## Transmission limits

The bridge limits local TX residence to one second from the first accepted
fragment, including waits before driver handoff. Stale jobs return
`ESP_ERR_TIMEOUT`. Active or staged updates and in-flight TX requests are
mutually exclusive. Lab firmware also caps residence by the remaining
GeoNetworking lifetime and applies the DCC gate described below.

USB and BLE share the TX pool, the transmit task and the DCC gate. A result
returns only to the transport that submitted the request.

A successful result means that the private HMAC API returned success. It is
not an over-the-air acknowledgement. The echo contains the submitted bytes;
hardware sequence insertion and FCS generation can change what goes on air.
The adapter propagates the HMAC call's declared `esp_err_t` return, which the
original C implementation ignored. The private API and its ownership
assumptions still need RF bench validation against the pinned binary libraries.

A missing reply leaves the submission outcome unknown. Request IDs provide
correlation only, so hosts must never retry automatically.

## Synthetic Workbench streams

The Lanephase app's synthetic streams use the ordinary type 2 TX path in the
Lab profile. The host supplies complete link, network and facilities frames,
including every ASN.1 field, source identity and generation timestamp. The
firmware does not interpret Workbench labels, sensor values or scenario state.
It accepts supported-size opaque frames of any facilities family, subject to
the same queue, deadline, connection and profile checks as other Lab requests.

The app builds unsigned or privately signed Lab frames with SHB, TSB, GUC, GAC
and GBC data profiles. It constructs and validates security envelopes and
GeoNetworking headers; the firmware transports their bytes. Lab firmware
disables the broadcast-only capture filter so it can receive GeoUnicast test
traffic. Configuration rejects a stale Lab sdkconfig that keeps the filter.
Community and Production capture defaults are unchanged.

The firmware adds no service-specific GeoNetworking routing, signing, channel
occupancy measurement or access-layer congestion control. An accepted
submission is not evidence of over-air reception. Validate the complete
host-to-radio path with an independent receiver before relying on RF results.

## DCC gate and external samples

Lab firmware accepts an external channel-busy sample over USB when no
calibrated on-board CCA source is selected (record type `0x40`). The sample is
ignored over BLE, on non-Lab profiles and when `CONFIG_LP_CCA_CALIBRATED`
selects the on-board source. The host bridge forwards one measured busy time per
input line. It does not estimate CBR from captures or invent probe readings.
Install `pyserial`, then pipe the probe's decimal microsecond output to the Lab
USB device:

```sh
probe-cbr --window-ms 100 | python3 scripts/dcc_sample_bridge.py /dev/cu.usbmodem1101
```

The firmware rejects malformed, out-of-order, too-fast and stale samples. An
adaptive update needs two consecutive samples 80 to 120 ms apart. Missing data
or a gap selects the restrictive duty fraction `δ = 0.0006`. The control value
updates every 200 ms using the adaptive algorithm in ETSI TS 102 687 V1.2.1
clause 5.4. The gate follows the Annex B packet occupancy timing and estimates
airtime conservatively at 10 MHz and 6 Mbit/s, including FCS, OFDM service and
tail bits, symbol padding, preamble and signalling time.

A closed gate returns the ordinary type 3 result with status
`0x0DCC0000 | waitMilliseconds`, a wait of 1 to 1,000 ms. The firmware does not
transmit or keep the job. The host must treat this as an explicit deferral and
may re-evaluate route, remaining lifetime and live inputs after the delay. The
gate depends on the quality and freshness of the external measurement. It is
not a calibrated CBR measurement or a claim of radio compliance.

Lab builds answer the read-only DCC snapshot (types 15 and 16) on USB and BLE.
It reports sample state, fallback, controller duty, remaining gate delay,
estimated airtime, radio queue occupancy and since-boot counters, without
changing measurement or transmission state. It distinguishes missing data from
an idle window and contains no device identifier. `CONFIG_LP_CCA_PROBE` sets a
flag in the snapshot, but the raw probe records stay separate USB-only type
`0x41` diagnostics. The snapshot is read atomically, so a query never makes the
radio worker wait for the gate mutex.

## Hop receipts

Only the Lab variant exposes TX reports. After the private HMAC call, the radio
worker observes a bounded completion window. The callback runs in the Wi-Fi task
and copies no driver pointers. A late or unmatched callback cannot trigger a
retry. The native MAC ACK qualification bit stays clear until the tests in
[VALIDATION.md](VALIDATION.md#native-hop-observations) pass. The firmware never
retransmits. The app can sign a private one-hop receipt after verifying an
incoming unicast and submit it through the ordinary DCC-controlled path.
Applications own issuer trust, receipt deadlines, alternate routes and duplicate
suppression.

## Developer lab identity

This optional local self-test is available on development builds, including
`rx-only`. Production and signed-update profiles exclude it. All operations
except status need a bonded owner with authenticated pairing and notifications
enabled. Headless Just Works enrollment cannot provision keys. Use only trusted
development firmware in a controlled Bluetooth environment.

The receiver generates two independent P-256 keys with PSA Crypto. One
AES-256-GCM envelope in NVS holds the private scalars, the pinned test authority
public key and the test records. Each save uses a fresh random 96-bit nonce.
The owner app supplies a per-receiver wrapping key over the encrypted BLE session
for each protected operation. The signing keys have no export command.

The protection is software only and assumes trusted firmware and RAM. Modified
firmware could capture the wrapping key. There is no hardware attestation,
secure deletion guarantee, trusted UTC source or rollback counter. The device
programs no eFuses. OTA keys and BLE bonds are separate. Only fixed transcripts
in the private Lanephase-Lab-v1 domain can be signed. No ETSI certificate,
traffic signing, authorization service or general signer is exposed.

After an interrupted create or rotation, reconnect and inspect the state before
issuing certificates. Never retry a mutation automatically. Remove the lab
identity with the original owner's client before changing owners. A lost wrapping
key cannot be recovered from exported JSON; recovery then needs a controlled
physical reset of lab storage. Erasing all NVS also removes unrelated settings
and bonds, and never happens automatically.

## Deterministic host test

A Lab host test drives USB and BLE producers through the real input and transmit
tasks on a virtual clock. It checks that each result returns only to its
producer with the original request ID, that pool exhaustion rejects only the
request that did not fit, that DCC wait codes count down with elapsed time and
that the receiver profile is unchanged afterwards. With `LP_TEST_TRACE_DIR` set,
the test writes a JSON Lines trace that depends only on the build configuration
and the virtual clock. `scripts/host_modes.sh TRACE_ROOT default lab rx-only`
runs the default, Lab and receive-only builds. CI runs it,
repeats each run, requires identical traces and keeps them as the
`firmware-host-traces` artifact.
