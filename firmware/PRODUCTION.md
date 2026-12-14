# Production provisioning and recovery

The `production` build is a separate factory profile for ESP32-C5. It selects
RSA Secure Boot v2, flash encryption in release mode, encrypted NVS, and OTA
rollback. The build outputs are **unsigned inputs** for an offline signer.
The development image catalog and serial recovery script exclude this profile.

The production partition table starts at `0x10000` to leave space for the
secure bootloader. It uses the final 128 KiB for shared NVS and adds an encrypted NVS
key partition. It is intended for blank factory units. An existing development
unit needs an authorized migration and re-enrollment before using that layout.

## Trust and release gates

- Keep the RSA-3072 signing key outside Git, build workers, and the Mac app.
  Record the matching public key digest, the authorized signer and the signed
  bootloader and application digests for each production release.
- Confirm the exact silicon revision, available eFuse slots, flash geometry,
  desired recovery port and ownership of the device before provisioning.
  Secure Boot and flash-encryption provisioning can permanently alter a chip.
- Validate the GPL-3.0 installation-information obligations for the intended
  distribution of locked devices before committing to a production fuse policy.
- Boot a signed image on a dedicated test device, verify rejection of an
  incorrectly signed image, and exercise an interrupted update and rollback.
  The current firmware confirms a pending image after Wi-Fi initialization,
  NVS owner-store initialization, and BLE advertising succeed.
- Verify deliberate first enrollment, failed and successful owner replacement,
  reboot persistence, NVS read/write failure, WLAN and BLE load together,
  minimum heap and stack margin, and an extended capture on each released board.
  On the Waveshare 1.69-inch board, qualify the panel orientation and
  colors, touch hit targets and wake behavior, and QR readability on the
  actual display. Verify iPhone enrollment end to end. Production enrollment
  still requires USB authorization; the touch interface cannot replace the
  owner.

For development recovery use the segmented release manifest. It preserves
the existing NVS and is intended for unprovisioned boards. Production units
need the separately authorized service or signed OTA path.

For a provisioned receiver, `python3 scripts/update_usb.py PORT SIGNED_APP.bin` stages
an application-only image over the running firmware's USB serial link. It
writes the inactive slot, requires hardware Secure Boot, and selects the slot
only after ESP-IDF accepts the signature. Restart after the uploader reports
success. Verify both power-loss behavior and rollback on a dedicated test unit.

For over-the-air updates, install `bleak` in a Python 3.11 or newer environment
on the enrolled maintenance computer and run
`python3 scripts/update_ble.py DEVICE SIGNED_APP.bin`. Use the
receiver's Bluetooth address or its macOS Bluetooth UUID. The transfer uses
the encrypted owner connection and reserves the inactive slot for that
connection. Disconnecting or timing out aborts staging. On success, restart
the receiver so that rollback-aware startup checks run.

On the offline signing station, run
`python3 scripts/sign_ota.py --private-key PRIVATE.pem --public-key PUBLIC.pem UNSIGNED_APP.bin SIGNED_APP.bin`.
It uses
`espsecure` Secure Boot v2, verifies against the provided public key, and
prints the resulting SHA-256. Ship only the signed application over BLE.
The first provisioned image must come from the board's production profile
with the signed board identity and release version. The receiver checks the
project name, board identity, increasing release version, and security version
before selecting a candidate. Bootloader rollback remains available if a
new image fails startup checks. Hardware anti-rollback eFuse policy is a
separate factory decision.

[ESP-IDF Secure Boot v2](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c5/security/secure-boot-v2.html) ·
[ESP-IDF OTA and rollback](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c5/api-reference/system/ota.html) ·
[GPL-3.0, section 6](https://www.gnu.org/licenses/gpl-3.0.html#section6)
