# Signed licences

A receiver can hold one licence that lets the Lanephase app unlock its paid
features without an in-app purchase. The firmware stays open source. The
function works only on a receiver that holds the issuer's public key, and it
accepts only licences that this key has signed for that receiver. The wire
format is in the [CTG1 contract](../protocol/ctg1/README.md#signed-licence-types-17-and-18).

## Trust model

| Key | Where it lives | Purpose |
| --- | --- | --- |
| Issuer private key | fnox, `LANEPHASE_LICENSE_P256_PEM`, never in the repository | Signs licences |
| Issuer public key | `firmware/license-public.pem`, receiver NVS, built into the app | Verifies licences |
| Device private key | Receiver NVS, created on the first Read, never exported | Proves which receiver answers |

A licence signs the SHA-256 of the device point, so it is useless on any other
receiver. The app must verify the record with its own copy of the issuer key and
ask the receiver to sign a fresh random challenge with the device key. Only both
checks together show that a genuine licence sits on the receiver it is talking
to. The capability bit, the status flags and the receiver's own verification are
conveniences, never proof.

What protects the keys on the receiver depends on the build:

* Development and Community builds keep NVS in plain flash. Anyone with USB
  access can read the device key, erase NVS and provision another issuer key.
  A licence on such a receiver can be copied together with its device key.
* Production builds enable Secure Boot, flash encryption and NVS encryption
  (`variants/production.defaults`). The device key then cannot be read out and
  the firmware that guards the write-once issuer key cannot be replaced.

Secure Boot and eFuses are not enabled on any receiver before release approval.
Until then, treat licences as a convenience for trusted testers.

## Create the issuer key (once)

On a trusted host:

```bash
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out issuer.pem
openssl pkey -in issuer.pem -pubout -out firmware/license-public.pem
```

Store the content of `issuer.pem` in fnox as `LANEPHASE_LICENSE_P256_PEM`, then
delete the file. Commit only `firmware/license-public.pem` and build the same
public key into the app. Losing the private key means no new licences. Leaking
it means every licence is forgeable until the app ships a new key.

## Provision a receiver

Over USB, once per receiver. The command sends the point from
`firmware/license-public.pem`:

```bash
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX provision
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX read
```

`read` creates the device key on first use and prints its point. A factory
reset keeps the issuer key, the device key and the licence. Erasing the whole
flash removes all three. The old licence is then worthless because the new
device key differs.

## Issue and install a licence

With the receiver on USB, one command does the whole run:

```bash
python3 firmware/scripts/license.py issue /dev/cu.usbmodemXXXX \
    --features live,rec,lab --to "Example University" --expires 2027-12-31
```

`issue` reads the device point, takes the next free licence number from the
ledger (`LP-YY-NNNN`, counted per year of issue; `--id` sets one), signs the
licence with the fnox key, records it in the ledger, installs it and checks the
receiver's proof for a fresh challenge. It stops before signing if the receiver
has no issuer key (add `--provision`, which writes it once and for good) or
already holds a licence (add `--replace`). If the install or the proof fails,
the licence stays recorded as signed. It is bound to that receiver alone, so
install the record from the ledger by hand.

The steps one by one, for a receiver that is not at hand:

```bash
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX read
python3 firmware/scripts/license.py sign --device <point> \
    --features live,rec,lab --to "Example University" --expires 2027-12-31
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX install --record <hex>
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX prove
```

`sign` builds the object with `iat` set to now, checks it against the schema
below, minifies it, signs it with the fnox key and checks the result against
`firmware/license-public.pem` before printing it. `--json` takes a complete
object instead and is checked the same way. `verify` checks both the signature
and the schema.

### Ledger

Every licence that `sign` or `issue` produces is appended to
`~/lanephase-licenses/ledger.jsonl` (`--ledger` or `LANEPHASE_LICENSE_LEDGER`
choose another file). Each line is one JSON event: `signed` holds the licence
object, the device point and the record, and `installed` follows once a
receiver stored the record and proved its device key, naming the licence it
replaced. The tool locks the file while it works and refuses a licence number
that is already recorded. `license.py list` prints the licences with their
state.

The ledger names licensees and stays out of every repository. Back it up with
the release keys: it is the only list of issued licence numbers and the basis
for a revocation list.

## Licence object, schema 1

The firmware stores the JSON byte for byte and never reads it. The fields are a
contract between the issuer and the app. Version and feature names live in
`protocol/ctg1/schema.json` (`license.version`, `license.features`), so
`scripts/license.py` and the generated `CTG1.swift` use the same list.

```json
{"v":1,"id":"LP-26-0007","iat":1797811200,"f":["live","rec","lab"],"exp":1830297599,"to":"Example University"}
```

| Field | Type | Required | Meaning |
| --- | --- | --- | --- |
| `v` | integer | yes | Schema version, `1`. The app rejects a licence with any other version. |
| `id` | string, 1–32 of `A-Z a-z 0-9 . _ -` | yes | Licence number for support, invoicing and a possible revocation list |
| `iat` | integer, Unix seconds | yes | Time of issue |
| `exp` | integer, Unix seconds, after `iat` | no | End of validity. Without it the licence does not expire. |
| `f` | array of distinct strings | yes | Unlocked features, see below |
| `to` | string, 1–64 printable characters | no | Licensee shown in the app. Name an organisation, never a person: any client with a secured session can read the record. |

The issuing tool rejects unknown fields. The app ignores unknown fields and
unknown feature names, so a later schema can add both without breaking older
apps.

| Feature | Unlocks |
| --- | --- |
| `live` | Live reception on the map and in the packet list |
| `rec` | Recording, playback, recording import and export |
| `lab` | Lab workbench, radio submission, lab certificates, DCC diagnostics (with Lab expert mode on) |

Two combinations are intended: a reception station (`live,rec`) and a lab
station (`live,rec,lab`).

### What the app does with it

The app treats a licence as valid only while the receiver that holds it is
connected, and only after all of these checks pass:

1. The record verifies under the issuer key built into the app, for the device
   point the receiver reports.
2. The receiver signs a fresh 32-byte challenge with that device key.
3. `v` is `1`, and `exp`, if present, lies in the future.

A feature is then unlocked if the in-app purchase or the licence grants it.
Disconnecting removes the licence's features at once and stops a recording that
depends on them. Every phone paired with a licensed receiver gets its features.

The receiver has no trusted clock, so only the app checks `exp`, against the
phone's clock. Setting that clock back defeats expiry. Keep the object under
384 bytes; schema 1 objects stay well below that.

Removing a licence needs USB or the authenticated owner over BLE. Installing
needs only a secured session, because the signature authorises it.
