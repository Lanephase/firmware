# Lanephase receiver settings v1

The optional [version 2 characteristic](receiver-settings-extension.json)
keeps the first 40 read bytes in the original layout, with protocol version 2.
The next two bytes advertise and read optional controls, currently the RGB
status light. The preferences write appends one boolean for this control.
Both characteristics use the same owner check and revision counter. Version 1
clients continue to read and set their existing preferences.

Add a contract entry, firmware tests and an app control for each new setting.
Gate the control on the receiver's reported capability. The app and firmware
use shared wire examples and compare their contracts during bridge tests and
when importing a firmware revision.

The [wire schema and vectors](receiver-settings.json) and each board's
[settings profile](../firmware/images.json) define the interface. A
client pins the wire codec and release verification key. The signed board
catalog supplies the model-specific data. Device capabilities further
restrict access at runtime.

## Adding a compatible board

1. Assign a unique stable ID and an unused settings code in `firmware/images.json`.
   Keep the code, flash size (`flashMiB`, the only flash size setting),
   protocol version and existing controls compatible across revisions. Add the
   sdkconfig fragment `firmware/boards/<id>.defaults` (no flash size lines),
   a hardware driver when necessary and the 480 × 570 PNG under
   `firmware/artwork/<id>.png`. Add the ID to the `boards` list of the
   `lanephase` firmware in `images.json` and a row to `docs/BOARDS.md`.
2. Provide the manufacturer, HTTPS product URL, localized hints and optional
   display dimensions. Set `contract.version`, `protocolMajor` and
   `minimumAppVersion`. List only supported channels. Community and Lab use
   BLE and USB updates plus recovery. Production only supports BLE and USB
   updates. Development certificate handling requires a separate explicit
   flag and the runtime permission.
3. For displays, choose sorted unique integer options and defaults for
   brightness, dimming and sleep. Each timer includes zero. CMake generates
   `lp_controls.h` from these options. The release builder includes the
   actual firmware language IDs, tags and native names from the UI catalog.
4. Keep `releaseEnabled` false until qualified. Enable it before packaging.
   The signed release index and each matching LPFW manifest contain the
   same complete board record. The newest stable index supplies automatic
   discovery. A manual package is scoped to the current installation.
   Adding a compatible board requires no update to the bundled app snapshot.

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

Use each signed language record’s explicit ID, independent of list order. Zero denotes
an unconfigured receiver. Do not renumber IDs. Automatic mode follows the
effective client language when the receiver is queried. Portuguese uses
the Portugal localization. Manual mode persists across reconnection.

The rate at offset 12 counts captures per second. The six counters at offset
16 count queued frames since boot, modulo 2^32. They are sampled independently.
Classification uses frame headers and service IDs. It also reads the bounded
inline signed-data envelope of the reference MAPEM and SPATEM
captures, without checking the signature. Encrypted, detached and unrecognized
frames count as other. This is diagnostic information, not ASN.1 validation
or proof of message authenticity.

## Reset behavior

Both interfaces require confirmation. Restart keeps settings. Forget removes
the board's BLE pairing and restarts. Factory reset additionally clears the
display preferences and the local Lab vault. It does not roll back firmware,
erase the entire flash, alter eFuses or remove data on the client. Remove
the old pairing in the client's Bluetooth settings if needed. The reset marker is
committed before reboot and cleared only after bond cleanup succeeds. Never
automatically repeat a command after a lost connection.

When adding a board, assign a new immutable code, define its maximum flags,
generate the app preview catalog, update the contract pin, and exercise both
the normal profile and its missing-peripheral paths. Changes to field meanings
or lengths require a new version.

## USB pairing and settings protection

[Receiver access v1](receiver-access.md) allows a Mac to pair over USB independently
of Bluetooth. USB pairing is on by default. The optional six-digit settings
PIN is off by default. Turning off pairing also removes the registered Mac.
