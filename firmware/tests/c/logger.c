// Exercise the actual embedded store against files and a strict encrypted-flash model.
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#define LP_STORE_ROOT "."
#define CONFIG_LP_MAX_PACKET_BYTES 2352
#define CONFIG_LP_RX_FREQUENCY_MHZ 5900
#define ESP_OK 0
static size_t total_ram, available_ram, largest_ram;
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define heap_caps_get_total_size(c) total_ram
#define heap_caps_get_free_size(c) available_ram
#define heap_caps_get_largest_free_block(c) largest_ram
#define heap_caps_malloc(n, c) ((void)(c), malloc(n))
#define esp_timer_get_time() 100
#define esp_random() 101
typedef struct {
    uint32_t size, address;
} esp_partition_t;
static esp_partition_t model = {0x5000, 0x1b000};
static uint8_t bytes[0x5000];
static bool sd;
bool lp_media_sd_mount(void) { return sd; }
#define esp_partition_find_first(t, st, l) (&model)
static int esp_partition_write(const esp_partition_t *f, size_t pos, const void *ptr, size_t n) {
    assert(pos % 16 == 0 && n % 16 == 0 && pos + n <= f->size);
    for (size_t i = pos; i < pos + n; i++)
        assert(bytes[i] == 0xff);
    memcpy(bytes + pos, ptr, n);
    return 0;
}
static int esp_partition_read(const esp_partition_t *f, size_t pos, void *ptr, size_t n) {
    assert(pos + n <= f->size);
    memcpy(ptr, bytes + pos, n);
    return 0;
}
static int esp_partition_erase_range(const esp_partition_t *f, size_t pos, size_t n) {
    assert(!pos && n == f->size);
    memset(bytes, 0xff, n);
    return 0;
}
#define esp_vfs_fat_info(path, total, avail) (*(total) = *(avail) = 1000000, 0)
#include "lp_store.c"
static uint8_t frame[2352] = {42};
static void check(lp_file_t f) {
    assert(f.id && f.size > 80);
    uint8_t *p = malloc(f.size);
    for (unsigned pos = 0; pos < f.size; pos += 475) {
        size_t n = f.size - pos > 475 ? 475 : f.size - pos;
        assert(store_read(f.id, pos, p + pos, n));
    }
    assert(!store_read(f.id, f.size, p, 1));
    assert(!store_read(f.id, UINT32_MAX, p, 1));
    unsigned pos = 0, blocks = 0;
    while (pos < f.size) {
        uint32_t n = word(p + pos + 4);
        assert(n >= 12 && pos + n <= f.size && word(p + pos + n - 4) == n);
        if (blocks > 1)
            assert(word(p + pos) == 6 && p[pos + 41] == 42);
        pos += n;
        blocks++;
    }
    assert(pos == f.size && blocks > 2);
    free(p);
}
int main(int argc, char **argv) {
    sd = argc > 1;
    lp_policy_t policy = {0x12345678, BUFFER_OFFLINE | ROTATE, 1, 2, 0, 1};
    store_init(policy);
    if (sd && !strcmp(argv[1], "recover")) {
        check(store_file(1));
        assert(access(temp, F_OK) != 0);
        return 0;
    }
    assert(store_start(100, 0));
    if (sd && !strcmp(argv[1], "crash")) {
        store_capture(101, frame, 13, -50, 0, 0);
        fwrite("torn", 1, 4, stream);
        fclose(stream);
        return 0;
    }
    for (int i = 1; i <= 2000; i++)
        store_capture(100 + i, frame, 1 + i % 2352, -50, 0, 0);
    if (sd) {
        assert(state.recording);
        store_tick(60000100, false);
        assert(!state.recording && count == 2 && files[0].id > 1);
        check(files[1]);
    } else {
        assert(!state.recording && count == 1);
        assert(!store_start(5000, 0));
        store_tick(4000, true);
        assert(snapshot.id && store_delete(snapshot.id));
    }
    check(files[0]);
    assert(!store_delete(0));
    if (sd) {
        uint8_t first_bytes[8], retry[8];
        assert(store_read(files[0].id, 0, first_bytes, 8) && reader);
        assert(store_read(files[0].id, 0, retry, 8) && !memcmp(retry, first_bytes, 8));
        store_tick(3000000, true);
        assert(!reader);
        assert(store_read(files[0].id, 0, retry, 8));
    }
    assert(store_delete(files[0].id));
    assert(!reader);
    assert(store_start(5000, 1700000000000000));
    store_capture(5100, frame, 31, -43, 0, 0);
    assert(store_stop());
    check(files[count - 1]);
    for (unsigned i = 0; i < 1000; i++)
        store_capture(6000 + i, frame, 100, -45, 0, 0);
    store_tick(10000, true);
    check(snapshot);
    assert(snapshot.id >= 0x80000000 && snapshot.size <= 8192 && state.drops);
    assert(store_delete(snapshot.id) && !store_file(0).id);
    // A connected manual recording survives reconnects and wraps in both directions.
    assert(store_start_ram(10000, 0));
    assert(!store_start(10000, 0) && !store_start_ram(10000, 0));
    for (int i = 0; i < 3000; ++i) {
        store_capture(10000 + i, frame, 1 + i % 1700, -50, 0, 0);
        store_tick(10000 + i, i % 2);
    }
    assert(store_ram_active() && !snapshot.id && state.drops && state.packets == 3000);
    assert(store_stop() && !state.recording && store_ram_manual());
    assert(!store_start_ram(14000, 0));
    check(snapshot);
    uint8_t *all = malloc(snapshot.size);
    assert(store_read(snapshot.id, 0, all, snapshot.size));
    for (uint32_t pos = 0; pos < snapshot.size; ++pos) {
        uint8_t b;
        assert(store_read(snapshot.id, pos, &b, 1) && b == all[pos]);
    }
    free(all);
    assert(store_delete(snapshot.id) && !store_ram_used());
    assert(store_start_ram(15000, 0) && store_stop() && !snapshot.id);
    policy.stop_full = 1;
    store_policy(policy);
    assert(store_start_ram(16000, 0));
    for (unsigned i = 0; i < 100; ++i)
        store_capture(16000 + i, frame, 1000, -40, 0, 0);
    assert(!state.recording && !head && snapshot.id && state.drops == 1);
    check(snapshot);
    assert(store_delete(snapshot.id));
    assert(store_start_ram(17000, 0));
    store_capture(17001, frame, 128, -40, 0, 0);
    store_tick(60017000, false);
    assert(snapshot.id && !state.recording && store_delete(snapshot.id));
    store_capture(70000000, frame, 128, -40, 0, 0);
    store_tick(130000000, false);
    assert(snapshot.id && !manual && store_delete(snapshot.id));
    uint32_t previous = store_file(1).id;
    assert(previous);
    policy.owner++;
    store_init(policy);
    assert(!store_file(1).id && !store_read(previous, 0, frame, 1));
    total_ram = available_ram = largest_ram = 8 * MIB;
    store_init(policy);
    assert(capacity == 6 * MIB);
    policy.stop_full = 0;
    store_policy(policy);
    assert(store_start_ram(0, 0));
    for (unsigned i = 0; i < 50000; ++i)
        store_capture(i, frame, 1 + i % 1024, -45, 0, 0);
    assert(store_stop() && snapshot.size > 6 * MIB - 1200 && state.drops);
    check(snapshot);
    // Compare the entire logical file with a freshly encoded sequence after repeated wraps.
    uint8_t expected[BLOCK], actual[BLOCK];
    uint32_t offset = prefix;
    for (uint32_t i = state.drops; i < 50000; ++i) {
        size_t n = lp_pcap_record(expected, sizeof expected, frame, 1 + i % 1024, i,
                                  CONFIG_LP_RX_FREQUENCY_MHZ, -45, 0);
        assert(n && store_read(snapshot.id, offset, actual, n) && !memcmp(actual, expected, n));
        offset += n;
    }
    assert(offset == snapshot.size && store_delete(snapshot.id));
    largest_ram = MIB + 123;
    store_init(policy);
    assert(capacity == MIB);
    available_ram = 2 * MIB;
    store_init(policy);
    assert(capacity == 8192);
    return 0;
}
