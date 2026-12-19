# Firmware release acceptance

GitHub is the source of truth for Lanephase releases. Release Please prepares
the version and changelog pull request for `firmware/`. During hardware
qualification the workflow runs in pull-request-only mode.

## Board eligibility

Set `releaseEnabled` in `firmware/images.json` for each board. Only a literal
JSON `true` qualifies a board for release builds, official signing, packaging
and upload verification. The Waveshare ESP32-C5-Touch-LCD-1.69 and
ESP32-C5-LCD-1.47 are currently enabled. The full catalog stays available for local board previews.
CI uses `--ci-all-boards` for unsigned inputs and disposable test keys only.
Eligibility never replaces the required physical qualification report.

Only enabled boards with packaged images enter the signed release index. The
switch takes effect in newly generated releases and does not revoke earlier
signatures. The catalog supplies manufacturer, product URL, chip, flash
capacity, optional display specifications, settings capabilities and localized
hints. The generator embeds `artwork/<id>.png` in the index and in the signed
package. Retailer offers are regional and served separately.

## OTA qualification

Signed BLE OTA was integrated in [PR #5](https://github.com/Lanephase/firmware/pull/5).
The software checks already exercised test-key signing and tamper rejection,
update state transitions, and the builds of all catalog boards.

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

## Lanephase firmware packages

A release contains a schema 3 `firmware-index.json`, its detached 64-byte
Ed25519 signature `firmware-index.json.sig` and one
`lanephase-<board>-<profile>-<tag>.lpfw` per qualified board/profile pair.
Only the `package` field denotes a GitHub download. The logical image IDs
in `file` identify the OTA and USB views inside the same package.

LPFW v1 uses a flat ZIP with stored entries, no extra fields, no comments,
no data descriptors and a 10 MiB limit. The files are `manifest.json`,
`manifest.sig`, `board.png`, then `bootloader.bin`, `partition-table.bin`,
`ota-data.bin` and `firmware.bin`. Production omits the three installation
components. The manifest binds component sizes and SHA-256 digests, board,
artwork, tag, minimum app version, CTG1 major version, profile and capabilities.
Ed25519 authenticates the exact JSON bytes. Each application also carries
the ESP-IDF RSA signature for its own profile. The packager verifies that
signature before signing the manifest. Clients pin the Ed25519 key. The
installed receiver checks its own RSA trust anchor on OTA.

A client may offer deliberate manual installation of a Community or Lab
package, including offline installation from an LPFW file. It identifies a
running receiver before downloading a USB update.
BLE and USB updates require matching profile and board hash, a newer version,
a compatible layout and permission. Production has no recovery payload.
An app must check live receiver capabilities independently of package metadata.

Keep private keys on the offline signer. Never place private keys in the output
directory. Use OpenSSL 3 or newer from `firmware/`.

### Signing identities

| Product | Receiver profile | Image | Pinned public key |
| --- | --- | --- | --- |
| Lanephase Community | 1 | open-ota and the identical app inside open-recovery | [community-public.pem](../firmware/community-public.pem) |
| Lanephase Lab | 1 | lab-ota and the identical app inside lab-recovery | [lab-public.pem](../firmware/lab-public.pem) |
| Lanephase Production | 2 | ota | [production-public.pem](../firmware/production-public.pem) |
| All profiles | Release catalog and package | firmware-index.json and manifest.json | [index-public.pem](../firmware/index-public.pem) |

Use the trusted signing host with OpenSSL 3, ESP-IDF's espsecure and fnox.
Review the exact commit, build provenance and board configuration before signing.
The build worker and CI receive no release secrets. Transfer the reviewed application
binary and its sdkconfig together. Run the following in firmware/. Use a fresh
destination per profile. Run the self-test before a signing session. It signs
random challenges and rejects crossed keys without creating a firmware image.

```sh
python3 scripts/profile_signing.py self-test
python3 scripts/profile_signing.py sign --profile community --board "$BOARD" --version "$VERSION" --build "$COMMUNITY_BUILD" --out "$COMMUNITY_APPS"
python3 scripts/profile_signing.py sign --profile lab --board "$BOARD" --version "$VERSION" --build "$LAB_BUILD" --out "$LAB_APPS"
python3 scripts/profile_signing.py sign --profile production --board "$BOARD" --version "$VERSION" --build "$PRODUCTION_BUILD" --out "$PRODUCTION_APPS"
```

The signer requests only the selected exec-only fnox entry. OpenSSL receives the
private key through a pipe. ESP-IDF assembles and verifies the detached RSA-PSS
signature. Neither private keys nor fnox configuration belong in the repository.
The public key fingerprints below are SHA-256 over DER SubjectPublicKeyInfo for
signer identification only. Never use these values as eFuse programming inputs.

- Community `50f44bb870ab931047c5f9978b672ddeb74a7cadb5902eba47791b1022e54eb8`
- Lab `729c2ded60a0c42974a4822c394b9ad57a32d23cb0add216175ea2696584ac58`
- Production `8dd2447d917b31d5719a44b30b91e1484c789422969c9776fc3ebb6a5c023e63`

After qualification, pass one --image tuple for each qualified combination.
Omit unqualified variants. Supply a new output directory and a stable tag.
Transfer the full build directory including flasher_args.json and its inputs.

```sh
python3 scripts/lpfw.py --tag "$TAG" --out "$PACKAGE" \
  --image "$BOARD" community "$COMMUNITY_BUILD" "$COMMUNITY_APPS/$BOARD.bin" \
  --image "$BOARD" lab "$LAB_BUILD" "$LAB_APPS/$BOARD.bin" \
  --image "$BOARD" production "$PRODUCTION_BUILD" "$PRODUCTION_APPS/$BOARD.bin"
python3 scripts/release_index.py verify "$PACKAGE" --public index-public.pem --tag "$TAG"
```

The packager verifies each OTA signature against its profile before signing the
index. Verification with the pinned index key repeats those checks before upload.
File-key test tools remain available for disposable CI builds and independent forks.

On an authorized upload machine, use
`python3 scripts/upload_draft.py "$PACKAGE" --tag "$TAG" --hardware-qualified --evidence "$REPORT"`
only with the approved stable tag (vMAJOR.MINOR.PATCH) and its existing
empty GitHub draft. This verifies the package, uploads the complete set,
downloads the assets again and compares them byte for byte. It cannot
create or publish a release. Stop on any error and inspect the draft.
Review the source correspondence and release evidence before publication.
CI uses disposable keys and never distributes its test packages.

To update artwork, regenerate the SVG and PNG files with
`python3 artwork/render.py` and librsvg. Refresh the app's offline catalog with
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
python3 scripts/build_images.py --variant open-ota --version "$VERSION" --board "$BOARD" --out "$INPUTS/community"
python3 scripts/build_images.py --variant lab --version "$VERSION" --board "$BOARD" --out "$INPUTS/lab"
COMMUNITY_BUILD="build-release-lanephase-$BOARD-open-ota"
LAB_BUILD="build-release-lanephase-$BOARD-lab"
```

Community and Production are receive-only. Every board offers the Lab profile.
Official signed Lab images exist only for boards with `releaseEnabled`. Changing Community ↔ Lab requires a deliberate USB
installation with a compatible partition layout. Both software profiles
require separate RSA keys. Verify cross-profile rejection in both directions.

### Private hardware report

Keep the report and hardware logs outside the package. See
[the validator](../firmware/scripts/qualification.py) and its
[synthetic test](../firmware/tests/test_qualification.py) for exact JSON keys.
Use schema 1 with tag, SHA-256 of the signed index bytes and of
`protocol/ctg1/schema.json`, and of the client matrix. The client project
supplies that matrix (`--clients`); it names the client platforms and which
checks each adds or omits. Every check runs on at least one platform.
Include one physical run for each indexed board, image and client platform.
Supply device revision, OS version, app and previous
distributed app build identifiers (e.g. 0.1.0+1), legacy receiver version and
the digest of a nonempty private log named <sha256>.log next to the report.
Only record actual passes. Test the previous app with this candidate, the
candidate app with a supported previous receiver and an incompatible receiver.
For recovery images interrupt a transfer,
reconnect and verify safe recovery. OTA requires rollback and wrong-image checks.
Reviewers must authenticate logs and check the builds against distribution records.
The upload tool checks completeness and hashes. GitHub manual publication and
the truth of operator assertions remain separate review responsibilities.
