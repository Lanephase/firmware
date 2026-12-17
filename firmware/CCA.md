# ESP32-C5 Lab channel-busy measurements

The standard build uses external USB measurements and applies the restrictive
fallback while measurements are missing. It never substitutes packet counts,
RSSI of received frames, or the separate IEEE 802.15.4 CCA counter for WLAN
channel busy time. The experimental on-board path is disabled by default.
No physical calibration data ships with this repository.

## Counter characterization

Use a separate Lab build with CONFIG_LP_CCA_PROBE=y. The private ESP-IDF
6.1.1 PHY archive is pinned by SHA-256 in main/CMakeLists.txt. Its
phy_set_cca_cnt function accepts a 27-bit window and a start argument.
phy_get_cca_cnt returns a status bit and two 27-bit values. The physical
meaning, integration clock, status polarity, bandwidth, sensitivity, response
to undecodable energy, treatment of own TX and behaviour in 11p mode are
unverified. The initial LP_CCA_WINDOW value of 4,000,000 ticks is a trial
setting. No assumption that these ticks are microseconds is made. The code
never sets the radio's CCA threshold.

The probe re-arms every 100 ms and emits USB-only COBS/CRC32 CTG1 type
0x41. The 40-byte little-endian header contains sequence at 8, actual
elapsed microseconds at 12, window ticks at 16, raw channels at 20 and 24,
accepted busy microseconds at 28 (0xffffffff when unavailable), device
eFuse MAC at 32, frequency index (MHz minus 5860 divided by 10) at 38,
and the status immediately after arming and at the end in bits 0 and 1
at 39. The device identifier is local diagnostic data. Keep it with the
measurement record. Captures can contain interleaved records and gaps.

Decode an existing binary capture with
`python3 scripts/cca_probe.py decode < capture.ctg1` and save the CSV.
Pair each observation with an independently timed, calibrated reference on
the same channel and antenna path. Verify the true integration interval
with timed pulses, including pulses near each end of the window. Verify
threshold, bandwidth, saturation, temperature, blind intervals, and the
effect of local transmissions. A fitted curve alone cannot verify these.
Reject a counter that measures events instead of busy duration. Repeat
qualification after radio, antenna, device, tick-window or channel changes.

## Calibration gate

Fill reference_us with the reference busy duration in each 100 ms window
and split with fit or check from independent measurement runs. Keep unique
sequence numbers from one boot. Include at least ten paired windows near
each of 0, 25, 50, 75 and 100 percent in each split. The offline tool
selects a linear relationship on the fit split, checks the held-out split,
and requires the maximum absolute error in both to be at most 2.5 percentage
points. This is a local engineering acceptance criterion. It is not a
standardized conformance test. The status bit must change in every window
and have consistent final polarity. If neither candidate passes, the
firmware must continue using external measurements or restrictive DCC.

`python3 scripts/cca_probe.py fit paired.csv /tmp/lp_cca_profile.h`
checks the data. A dedicated Lab build with CONFIG_LP_CCA_CALIBRATED=y
requires the original measured CSV as the absolute CMake parameter
LP_CCA_PROFILE. CMake reruns validation. Firmware checks the MAC, channel,
tick window, transition and 98–102 ms timing envelope, rejects values
outside the observed range and adds the largest observed residual plus
one microsecond to the estimated load. The calibrated build disables
external USB samples. Missing or rejected observations cannot open the
gate as if the channel were idle. No calibration has been performed yet.
