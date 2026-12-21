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

```bash
python3 firmware/scripts/license.py sign --device <point> --json '{"v":1,"tier":"pro","exp":null}'
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX install --record <hex>
python3 firmware/scripts/license.py usb /dev/cu.usbmodemXXXX prove
```

The tool minifies the JSON, signs it with the fnox key and checks the result
against `firmware/license-public.pem` before printing it. The firmware does not
interpret the JSON. Its fields are a contract between the issuer and the app.
The receiver has no trusted clock, so expiry can only be enforced by the app.
Keep the object under 384 bytes.

Removing a licence needs USB or the authenticated owner over BLE. Installing
needs only a secured session, because the signature authorises it.
