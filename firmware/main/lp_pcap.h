#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Write a little-endian PCAPNG section and radiotap interface header.
 * The section comment marks whether timestamps are UTC epoch time or relative
 * to the start of an unsynchronized capture session.
 * Returns the byte count, or zero when out is null or cap is too small.
 */
size_t lp_pcap_header(uint8_t *out, size_t cap, bool utc);

/*
 * Append one Enhanced Packet Block containing a radiotap header and a raw
 * 802.11 frame. frame must not contain an FCS and must contain 1..4096 bytes.
 * timestamp_us uses microseconds, as selected by the interface's default
 * timestamp resolution. drops is stored in the EPB drop-count option.
 * Returns the byte count, or zero for invalid input or insufficient capacity.
 */
size_t lp_pcap_record(uint8_t *out, size_t cap, const uint8_t *frame, size_t len,
                      uint64_t timestamp_us, uint16_t frequency, int8_t rssi,
                      uint32_t drops);
