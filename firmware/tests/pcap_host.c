#include "../main/lp_pcap.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint16_t get_u16le(const uint8_t *in) {
    return (uint16_t)in[0] | (uint16_t)((uint16_t)in[1] << 8);
}

static uint32_t get_u32le(const uint8_t *in) {
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
}

static uint64_t get_u64le(const uint8_t *in) {
    return (uint64_t)get_u32le(in) | ((uint64_t)get_u32le(in + 4) << 32);
}

static void check_header(bool utc, const char *comment, size_t expected_size) {
    uint8_t out[256];
    memset(out, 0xa5, sizeof(out));
    size_t size = lp_pcap_header(out, sizeof(out), utc);
    assert(size == expected_size);
    assert(get_u32le(out) == 0x0a0d0d0a);
    assert(get_u32le(out + 4) == size - 20u);
    assert(get_u32le(out + 8) == 0x1a2b3c4d);
    assert(get_u16le(out + 12) == 1u);
    assert(get_u16le(out + 14) == 0u);
    assert(get_u64le(out + 16) == UINT64_MAX);

    size_t comment_len = strlen(comment);
    assert(get_u16le(out + 24) == 1u);
    assert(get_u16le(out + 26) == comment_len);
    assert(memcmp(out + 28, comment, comment_len) == 0);
    size_t shb_len = get_u32le(out + 4);
    size_t padded_comment_len = (comment_len + 3u) & ~(size_t)3u;
    assert(get_u16le(out + 28u + padded_comment_len) == 0u);
    assert(get_u16le(out + 30u + padded_comment_len) == 0u);
    assert(get_u32le(out + shb_len - 4u) == shb_len);

    size_t idb = shb_len;
    assert(get_u32le(out + idb) == 1u);
    assert(get_u32le(out + idb + 4u) == 20u);
    assert(get_u16le(out + idb + 8u) == 127u);
    assert(get_u16le(out + idb + 10u) == 0u);
    assert(get_u32le(out + idb + 12u) == 5120u);
    assert(get_u32le(out + idb + 16u) == 20u);

    uint8_t short_out[255];
    memset(short_out, 0xa5, sizeof(short_out));
    assert(lp_pcap_header(short_out, size - 1u, utc) == 0u);
    for (size_t i = 0; i < sizeof(short_out); ++i) {
        assert(short_out[i] == 0xa5u);
    }
    assert(lp_pcap_header(NULL, sizeof(out), utc) == 0u);
}

static void check_record(void) {
    const uint8_t frame[] = {0x08u, 0x01u, 0x02u, 0xffu, 0x7eu};
    const uint64_t timestamp = UINT64_C(0x123456789abcdef0);
    const uint32_t drops = 0x76543210u;
    uint8_t out[256];
    memset(out, 0xa5, sizeof(out));

    size_t size = lp_pcap_record(out, sizeof(out), frame, sizeof(frame), timestamp,
                                 5180u, (int8_t)-47, drops);
    size_t packet_len = 13u + sizeof(frame);
    size_t padded_packet_len = (packet_len + 3u) & ~(size_t)3u;
    assert(size == 48u + padded_packet_len);
    assert(size - sizeof(frame) <= 128u);
    assert(get_u32le(out) == 6u);
    assert(get_u32le(out + 4u) == size);
    assert(get_u32le(out + 8u) == 0u);
    assert(get_u32le(out + 12u) == (uint32_t)(timestamp >> 32));
    assert(get_u32le(out + 16u) == (uint32_t)timestamp);
    assert(get_u32le(out + 20u) == packet_len);
    assert(get_u32le(out + 24u) == packet_len);
    assert(out[28] == 0u && out[29] == 0u);
    assert(get_u16le(out + 30u) == 13u);
    assert(get_u32le(out + 32u) == ((1u << 3) | (1u << 5)));
    assert(get_u16le(out + 36u) == 5180u);
    assert(get_u16le(out + 38u) == 0u);
    assert((int8_t)out[40] == -47);
    assert(memcmp(out + 41u, frame, sizeof(frame)) == 0);
    for (size_t i = packet_len; i < padded_packet_len; ++i) {
        assert(out[28u + i] == 0u);
    }

    size_t options = 28u + padded_packet_len;
    assert(get_u16le(out + options) == 4u);
    assert(get_u16le(out + options + 2u) == 8u);
    assert(get_u64le(out + options + 4u) == drops);
    assert(get_u16le(out + options + 12u) == 0u);
    assert(get_u16le(out + options + 14u) == 0u);
    assert(get_u32le(out + size - 4u) == size);

    uint8_t short_out[256];
    memset(short_out, 0xa5, sizeof(short_out));
    assert(lp_pcap_record(short_out, size - 1u, frame, sizeof(frame), timestamp,
                          5180u, -47, drops) == 0u);
    for (size_t i = 0; i < sizeof(short_out); ++i) {
        assert(short_out[i] == 0xa5u);
    }
    assert(lp_pcap_record(NULL, sizeof(out), frame, sizeof(frame), timestamp,
                          5180u, -47, drops) == 0u);
    assert(lp_pcap_record(out, sizeof(out), NULL, sizeof(frame), timestamp,
                          5180u, -47, drops) == 0u);
    assert(lp_pcap_record(out, sizeof(out), frame, 0u, timestamp,
                          5180u, -47, drops) == 0u);
    assert(lp_pcap_record(out, sizeof(out), frame, 4097u, timestamp,
                          5180u, -47, drops) == 0u);
}

static void check_padding_and_maximum_frame(void) {
    uint8_t frame[4096] = {0};
    uint8_t out[8192];
    for (size_t len = 1u; len <= 4u; ++len) {
        size_t size = lp_pcap_record(out, sizeof(out), frame, len, 7u, 2412u, -90, 0u);
        assert(size != 0u);
        assert(size - len <= 128u);
        assert(size % 4u == 0u);
        assert(get_u32le(out + size - 4u) == size);
    }
    size_t max_size = lp_pcap_record(out, sizeof(out), frame, sizeof(frame),
                                     0u, 2412u, -90, 0u);
    assert(max_size != 0u);
    assert(max_size - sizeof(frame) <= 128u);
    assert(get_u32le(out + 20u) == sizeof(frame) + 13u);
}

int main(void) {
    check_header(false, "Lanephase:relative", 76u);
    check_header(true, "Lanephase:UTC", 72u);
    check_record();
    check_padding_and_maximum_frame();
    puts("PCAPNG host tests passed");
    return 0;
}
