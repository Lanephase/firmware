# Firmware release acceptance

GitHub is the source of truth for Lanephase releases. Release Please prepares
the version and changelog pull request for `firmware/`. During hardware
qualification the workflow runs in pull-request-only mode.

## OTA qualification

Signed BLE OTA was integrated in [PR #5](https://github.com/Lanephase/firmware/pull/5).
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
- Check that the selected flash size matches the physical board. Verify the
  shared 128 KiB NVS and both OTA slots after offline migration. Confirm the
  lab write reserve leaves owner re-enrollment and OTA bookkeeping functional.
- Qualify each board included in the release. Prepare the application images
  offline, verify signatures and checksums, and validate a prerelease against
  the exact release workflow. Attach only qualified images to GitHub Releases.
- Read back published images and compare them byte-for-byte with the approved
  files. Keep the signing key outside GitHub and record the trust anchor and
  image digests with the release evidence.

## Lanephase macOS release package

A qualified GitHub release includes `firmware-index.json`, its detached
64-byte Ed25519 signature `firmware-index.json.sig` and every listed binary.
Schema 2 signs the exact UTF-8 bytes. The index embeds a 480 × 570 PNG per
board as Base64, so each release retains its own graphics without a separate
asset host. The drawings are schematic and do not document pin locations.
Each image is bound to the tag, board, chip, mode, size and SHA-256 digest.
Only recovery images include flash segments. The signed OTA app additionally
requires the independent RSA-3072 Secure Boot signature and board identity.

The Mac pins the SubjectPublicKeyInfo DER encoding of `firmware/index-public.pem`.
Coordinate key changes with the app before using a new signer. Keep private
keys on the offline signer. Never place private keys in the output directory.
Use OpenSSL 3 or newer. From `firmware/`, generate the input manifest with
`scripts/build_images.py` using the exact Cargo version without a v prefix.
For each qualified board prepare a signed production app named
`<board-id>.bin` in a separate directory using `scripts/sign_ota.py`.

After hardware qualification, package only the tested boards. Repeat
`--board` for each one. Omit both OTA options for a recovery-only package.
The output directory must be new.

```sh
python3 scripts/release_index.py package --source "$IMAGES" --out "$PACKAGE" \
  --board waveshare-c5-touch-lcd-169 --private "$INDEX_KEY" --public index-public.pem \
  --ota "$SIGNED_APPS" --ota-public "$SECURE_BOOT_PUBLIC"
python3 scripts/release_index.py verify "$PACKAGE" --public index-public.pem --tag "$TAG"
```

On an authorized upload machine, use
`python3 scripts/upload_draft.py "$PACKAGE" --tag "$TAG" --hardware-qualified --evidence "$REPORT"`
only with the approved stable tag (vMAJOR.MINOR.PATCH) and its existing
empty GitHub draft. This verifies the package, uploads the complete set,
downloads the assets again and compares them byte for byte. It cannot
create or publish a release. Stop on any error and inspect the draft.
Review the source correspondence and release evidence before publication.
CI uses disposable keys and never distributes its test packages.

To update artwork, regenerate the SVG and PNG files with
`python3 artwork/render.py` and librsvg. Export the offline catalog with
`python3 scripts/release_index.py preview /path/to/App/Resources/FirmwareBoards.json`.


### Owner-flashable boards

Firmware 0.11.0 adds profile 1 for stock ESP32-C5 boards. Use a dedicated,
persistent offline RSA-3072 signing key for this profile. Keep the Ed25519
index key and factory signing key separate. Never use a disposable CI key
for distributed images. Follow [Espressif’s software verification guidance](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c5/security/secure-boot-v2.html).
The key in the first signature block of the installed app authenticates updates.
There is no hardware root of trust against physical replacement of flash contents.
Changing that key requires a new trusted USB installation.

From firmware/ build the inputs in a fresh directory. Transfer them to the
offline signer. Never flash or distribute unsigned build inputs.

```sh
BOARD=waveshare-c5-touch-lcd-169
python3 scripts/build_images.py --open-ota --version "$VERSION" --board "$BOARD" --out "$INPUTS"
python3 scripts/sign_ota.py --private-key "$OPEN_KEY" --public-key "$OPEN_PUBLIC" \
  "$INPUTS/$BOARD.unsigned.bin" "$SIGNED/$BOARD.bin"
python3 scripts/release_index.py package --source "$INPUTS" --out "$PACKAGE" \
  --board "$BOARD" --private "$INDEX_KEY" --public index-public.pem \
  --open-ota "$SIGNED" --open-ota-public "$OPEN_PUBLIC"
```

Sign the initial app as well as every update. The packager verifies that the
signed app matches the build, generates open-recovery and open-ota together
and checks that the installed app matches the OTA bytes. Use the Mac manager
for the initial USB installation. Check the existing partition layout before
migration. Never use a production board for this procedure. Subsequent
updates require a higher version, the same board profile and the same signer.
The private report must cover both artifacts including wrong-key and unsigned
image rejection. Do not claim physical qualification based on host tests.

### Private hardware report

Keep the report and hardware logs outside the package. See
[the validator](../firmware/scripts/qualification.py) and its
[synthetic test](../firmware/tests/test_qualification.py) for exact JSON keys.
Use schema 1 with tag, SHA-256 of the signed index bytes and of
`protocol/ctg1/schema.json`. Include one physical run for each indexed board,
image and Apple platform. Supply device revision, OS version, app and previous
distributed app build identifiers (e.g. 0.1.0+1), legacy receiver version and
the digest of a nonempty private log named <sha256>.log next to the report.
Only record actual passes. Test the previous app with this candidate, the
candidate app with a supported previous receiver and an incompatible receiver.
Test USB recovery on macOS only. For recovery images interrupt a transfer,
reconnect and verify safe recovery. OTA requires rollback and wrong-image checks.
Reviewers must authenticate logs and check the builds against distribution records.
The upload tool checks completeness and hashes. GitHub manual publication and
the truth of operator assertions remain separate review responsibilities.
