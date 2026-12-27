#include "lp_pcap.h"

enum {
    LP_PCAP_LINKTYPE_IEEE80211_RADIOTAP = 127,
    LP_PCAP_SNAPLEN = 5120,
    LP_PCAP_RADIOTAP_LEN = 13,
    LP_PCAP_MAX_FRAME_LEN = 4096,
};

static void put_u16le(uint8_t *out, uint16_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void put_u32le(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static void put_u64le(uint8_t *out, uint64_t value) {
    put_u32le(out, (uint32_t)value);
    put_u32le(out + 4, (uint32_t)(value >> 32));
}

static size_t padded4(size_t size) {
    return (size + 3u) & ~(size_t)3u;
}

size_t lp_pcap_header(uint8_t *out, size_t cap, bool utc) {
    static const uint8_t relative_comment[] = "Lanephase:relative";
    static const uint8_t utc_comment[] = "Lanephase:UTC";
    const uint8_t *comment = utc ? utc_comment : relative_comment;
    const size_t comment_len = utc ? sizeof(utc_comment) - 1u : sizeof(relative_comment) - 1u;
    const size_t shb_len = 28u + 4u + padded4(comment_len) + 4u;
    const size_t total_len = shb_len + 20u;

    if (!out || cap < total_len) {
        return 0;
    }

    size_t i = 0;

    /* Section Header Block */
    put_u32le(out + i, 0x0a0d0d0au);
    put_u32le(out + i + 4, (uint32_t)shb_len);
    put_u32le(out + i + 8, 0x1a2b3c4du);
    put_u16le(out + i + 12, 1u);
    put_u16le(out + i + 14, 0u);
    put_u64le(out + i + 16, UINT64_MAX);
    i += 24u;
    put_u16le(out + i, 1u); /* opt_comment */
    put_u16le(out + i + 2, (uint16_t)comment_len);
    i += 4u;
    for (size_t j = 0; j < comment_len; ++j) {
        out[i + j] = comment[j];
    }
    for (size_t j = comment_len; j < padded4(comment_len); ++j) {
        out[i + j] = 0;
    }
    i += padded4(comment_len);
    put_u32le(out + i, 0u); /* end options */
    put_u32le(out + i + 4u, (uint32_t)shb_len);
    i += 8u;

    /* Interface Description Block. The default timestamp resolution is 10^-6. */
    put_u32le(out + i, 1u);
    put_u32le(out + i + 4u, 20u);
    put_u16le(out + i + 8u, LP_PCAP_LINKTYPE_IEEE80211_RADIOTAP);
    put_u16le(out + i + 10u, 0u);
    put_u32le(out + i + 12u, LP_PCAP_SNAPLEN);
    put_u32le(out + i + 16u, 20u);

    return total_len;
}

size_t lp_pcap_record(uint8_t *out, size_t cap, const uint8_t *frame, size_t len,
                      uint64_t timestamp_us, uint16_t frequency, int8_t rssi,
                      uint32_t drops) {
    const size_t packet_len = LP_PCAP_RADIOTAP_LEN + len;
    const size_t padded_packet_len = padded4(packet_len);
    const size_t block_len = 48u + padded_packet_len;

    if (!out || !frame || len == 0u || len > LP_PCAP_MAX_FRAME_LEN || cap < block_len) {
        return 0;
    }

    /* Enhanced Packet Block */
    put_u32le(out, 6u);
    put_u32le(out + 4u, (uint32_t)block_len);
    put_u32le(out + 8u, 0u); /* interface ID */
    put_u32le(out + 12u, (uint32_t)(timestamp_us >> 32));
    put_u32le(out + 16u, (uint32_t)timestamp_us);
    put_u32le(out + 20u, (uint32_t)packet_len);
    put_u32le(out + 24u, (uint32_t)packet_len);

    /* Radiotap fields: channel (bit 3) and dBm antenna signal (bit 5). */
    out[28] = 0u; /* version */
    out[29] = 0u; /* pad */
    put_u16le(out + 30u, LP_PCAP_RADIOTAP_LEN);
    put_u32le(out + 32u, (1u << 3) | (1u << 5));
    put_u16le(out + 36u, frequency);
    put_u16le(out + 38u, 0u); /* channel flags unknown */
    out[40] = (uint8_t)rssi;
    for (size_t j = 0; j < len; ++j) {
        out[41u + j] = frame[j];
    }
    for (size_t j = packet_len; j < padded_packet_len; ++j) {
        out[28u + j] = 0u;
    }

    size_t i = 28u + padded_packet_len;
    put_u16le(out + i, 4u); /* epb_dropcount */
    put_u16le(out + i + 2u, 8u);
    put_u64le(out + i + 4u, drops);
    put_u32le(out + i + 12u, 0u); /* end options */
    put_u32le(out + i + 16u, (uint32_t)block_len);

    return block_len;
}
