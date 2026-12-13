# Firmware release acceptance

GitHub is the source of truth for Lanephase releases. Release Please prepares
the version and changelog pull request for `firmware/`. During hardware
qualification the workflow runs in pull-request-only mode.

## OTA qualification

The signed BLE implementation is locally available at commit `a1d7c88`.
The software checks already exercised test-key signing and tamper rejection,
update state transitions, and all five ESP32-C5 board builds.

Before publishing firmware images, record the board revision and exact
candidate commit, then complete these acceptance checks:

- Provision a dedicated Waveshare ESP32-C5 Touch LCD 1.69 with the approved
  trust anchor and verify that the enrolled BLE owner can install an update.
- Reject an image signed with another key, a modified image, the wrong board,
  and a downgrade. Verify that other BLE clients cannot initiate an update.
- Interrupt staging, remove power during an update, and demonstrate rollback
  from an image that fails startup checks. Confirm owner bonds survive.
- Qualify each board included in the release. Prepare the application images
  offline, verify signatures and checksums, and validate a prerelease against
  the exact release workflow. Attach only qualified images to GitHub Releases.
- Read back published images and compare them byte-for-byte with the approved
  files. Keep the signing key outside GitHub and record the trust anchor and
  image digests with the release evidence.
