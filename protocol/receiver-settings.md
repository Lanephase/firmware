# Lanephase receiver settings v1

The [wire schema and vectors](receiver-settings.json) and each board's
[settings profile](../firmware/images.json) define the interface. The Apple
client pins both to a reviewed firmware commit and uses its bundled board
catalog. A BLE name, board artwork or a firmware download is never a capability
grant.

| Profile code | Receiver | Maximum controls |
| --- | --- | --- |
| 1 | Seeed XIAO ESP32-C5 | Common |
| 2 | Waveshare C5 Zero | Common |
| 3 | Waveshare C5 Touch LCD 1.69 | Common, display, touch, backlight, idle timers |
| 4 | joy-it SBC-ESP32C5 | Common |
| 5 | OpenTrafficMap I5R R1 | Common |

Common features include identity, connection, receive telemetry, restart,
forget pairing and factory reset. Firmware installation still requires CTG1
capabilities, a supported signing profile and a verified board-specific image.
Settings never enable transmission or change firmware trust, flash layout,
secure boot, radio policy or device credentials.

## Negotiation

1. Complete encrypted owner pairing, enable CTG1 notifications, query identity
   and discover capabilities. Derive the expected 12-hex board hash from the
   board ID, prefixed with `open:` for Community or `lab:` for Lab. Production and development use the bare ID.
2. Read the encrypted settings characteristic. Match the profile code, hash,
   flash layout, protocol version and allowed feature mask. Ignore unknown
   profiles or malformed replies. Discard state on disconnect or re-identification.
3. Runtime flags can only reduce the static profile. Display failure removes
   display controls. Without PWM, brightness and timers disappear. Without
   touch, idle timers disappear so the screen cannot become inaccessible.
   During OTA no controls are available. A staged update allows only restart.
4. Save all five preferences together with the last observed revision. The
   board rejects unknown operations, incorrect lengths, unsupported settings,
   invalid values and stale revisions. Read again after the ATT response.
   Another writer can change settings while a draft is open. Refresh and
   reconcile rather than replaying a rejected or interrupted change.

## Wire values

Multi-byte fields are unsigned little-endian. Reads return 40 bytes. Writes
use the acknowledged ATT write operation and carry exactly 12 bytes for a
preference update or 7 bytes for a command. The first three bytes carry
version, board code and flags (read) or operation (write). Bytes 3–6 are the
revision. Preference bytes 7–11 carry brightness in percent, dim and sleep
delays in seconds, language ID and automatic language selection (0 or 1).
A delay of zero disables that timer. Sleep takes precedence. The first touch
after dimming or sleep wakes the backlight without selecting a control.

Language IDs are one-based indices into the schema language list. Zero denotes
an unconfigured receiver. Do not renumber IDs. Automatic mode follows the
effective Apple app language when the receiver is queried. Portuguese uses
the Portugal localization. Manual mode persists across reconnection.

The rate at offset 12 counts captures per second. The six counters at offset
16 count queued frames since boot, modulo 2^32. They are sampled independently.
Classification uses frame headers and service IDs. Secured and unrecognized
frames count as other. This is diagnostic information, not ASN.1 validation
or proof of message authenticity.

## Reset behavior

Both interfaces require confirmation. Restart keeps settings. Forget removes
the board's BLE pairing and restarts. Factory reset additionally clears the
display preferences and the local Lab vault. It does not roll back firmware,
erase the entire flash, alter eFuses or remove data on Apple devices. Remove
the old pairing in Apple Bluetooth settings if needed. The reset marker is
committed before reboot and cleared only after bond cleanup succeeds. Never
automatically repeat a command after a lost connection.

When adding a board, assign a new immutable code, define its maximum flags,
generate the app preview catalog, update the contract pin, and exercise both
the normal profile and its missing-peripheral paths. Changes to field meanings
or lengths require a new version.
