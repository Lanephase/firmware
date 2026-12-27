#include "esp_vfs_fat.h"
#include <stdlib.h>
#include <strings.h>
// Single writer. Only completed immutable files are exposed to the transport.
#include "lp_store.h"
#include "lp_controls.h"
#include "lp_media.h"
#include "lp_pcap.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>

#define MIB 1048576u
#define BLOCK (CONFIG_LP_MAX_PACKET_BYTES + 128)
#define MAX_FILES 64
#ifndef LP_STORE_ROOT
#define LP_STORE_ROOT "/lpstore"
#endif
#define MAGIC 0x31474f4cU
typedef struct {
    uint32_t magic, owner, id, size;
} flash_header_t;
static lp_policy_t cfg;
static lp_logger_ui_t state;
static const esp_partition_t *flash;
static FILE *stream;
// The single storage worker also serializes hashing, reads, rotation and deletion.
// Keep the FAT cluster cursor between consecutive blocks of a large recording.
static FILE *reader;
static uint32_t reader_id, reader_pos;
static int64_t reader_until;
static void close_reader(void) {
    if (reader)
        fclose(reader);
    reader = NULL;
    reader_id = reader_pos = 0;
}
static char directory[32], temp[48];
static lp_file_t files[MAX_FILES], active, snapshot;
static unsigned count;
static uint32_t serial, limit, last_flush, pending_losses, header_size;
static int64_t start, anchor, origin, flushed, space_checked;
static bool failed;
static uint8_t block[BLOCK], tail[16];
static unsigned used;
static uint8_t *ring;
static uint32_t capacity, prefix, head, occupied;
static bool manual;
static int64_t ring_start, ring_origin;

static uint32_t word(const uint8_t *src) {
    uint32_t v;
    memcpy(&v, src, 4);
    return v;
}
static void path(char *name, uint32_t id) {
    snprintf(name, 48, "%s/%08lX.PCG", directory, (unsigned long)id);
}
static uint32_t next_id(void) {
    if (++serial == 0 || serial >= 0x80000000u)
        serial = 1;
    return serial;
}
static void recover(void) {
    FILE *f = fopen(temp, "rb+");
    if (!f)
        return;
    uint32_t good = 0, blocks = 0;
    uint8_t prefix[8], suffix[4];
    while (good < 16 * MIB && fread(prefix, 1, 8, f) == 8) {
        uint32_t n = word(prefix + 4);
        uint32_t expected = blocks == 0 ? 0x0a0d0d0a : (blocks == 1 ? 1 : 6);
        if (n < 12 || n > sizeof(block) || n % 4 || word(prefix) != expected || fseek(f, n - 12, SEEK_CUR) ||
            fread(suffix, 1, 4, f) != 4 || word(suffix) != n)
            break;
        blocks++;
        good += n;
    }
    bool ok = good && ftruncate(fileno(f), good) == 0;
    fclose(f);
    if (blocks < 3) {
        unlink(temp);
        return;
    }
    char name[48];
    path(name, next_id());
    if (ok && count < MAX_FILES && !rename(temp, name))
        files[count++] = (lp_file_t){serial, good};
    else
        failed = true;
}
static bool scan(void) {
    snprintf(directory, sizeof directory, LP_STORE_ROOT "/%08lX", (unsigned long)cfg.owner);
    snprintf(temp, sizeof temp, "%s/OPEN.TMP", directory);
    if (mkdir(directory, 0700) && errno != EEXIST)
        return false;
    DIR *dir = opendir(directory);
    if (!dir)
        return false;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        unsigned long id;
        if (strlen(entry->d_name) != 12 || strcasecmp(entry->d_name + 8, ".PCG") ||
            sscanf(entry->d_name, "%8lx", &id) != 1 || !id || id >= 0x80000000u)
            continue;
        char name[48];
        path(name, id);
        struct stat st;
        if (stat(name, &st) || st.st_size <= 0 || st.st_size > 16 * MIB)
            continue;
        if (count == MAX_FILES) {
            closedir(dir);
            return false;
        }
        unsigned i = count++;
        while (i && files[i - 1].id > id) {
            files[i] = files[i - 1];
            --i;
        }
        files[i] = (lp_file_t){id, st.st_size};
        if (count == 1 || id > serial)
            serial = id;
    }
    closedir(dir);
    recover();
    return true;
}
// Keep at least a quarter of PSRAM and 1 MiB free for the radio, display and OTA.
// The transport and archive importer accept at most 16 MiB per file.
static void allocate_ring(void) {
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    size_t total = heap_caps_get_total_size(caps);
    size_t available = heap_caps_get_free_size(caps);
    size_t largest = heap_caps_get_largest_free_block(caps);
    size_t reserve = total / 4 > MIB ? total / 4 : MIB;
    size_t budget = available > reserve ? available - reserve : 0;
    if (budget > largest)
        budget = largest;
    if (budget > 16 * MIB)
        budget = 16 * MIB;
    for (capacity = budget & ~65535u; capacity; capacity /= 2) {
        ring = heap_caps_malloc(capacity, caps);
        if (ring)
            return;
        if (capacity <= 65536)
            break;
    }
    ring = malloc(8192);
    capacity = ring ? 8192 : 0;
}

void store_init(lp_policy_t policy) {
    close_reader();
    if (state.recording)
        store_stop();
    free(ring);
    state = (lp_logger_ui_t){0};
    prefix = head = occupied = count = used = 0;
    manual = false;
    space_checked = 0;
    snapshot = (lp_file_t){0};
    failed = false;
    flash = NULL;
    cfg = policy;
    allocate_ring();
    serial = esp_random() & 0x3fffffff;
    if (!cfg.owner) {
        failed = true;
        return;
    }
    if (lp_media_sd_mount()) {
        state.sd = scan();
        failed |= !state.sd;
        return;
    }
    flash = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "lp_log");
    if (!flash || !((flash->address == 0x12000 && flash->size == 0xe000) ||
                    (flash->address == 0x1b000 && flash->size == 0x5000)))
        return;
    state.flash = true;
    flash_header_t h;
    if (!esp_partition_read(flash, 0, &h, sizeof h) && h.magic == MAGIC && h.owner == cfg.owner && h.id &&
        h.size && h.size <= flash->size - sizeof h) {
        files[count++] = (lp_file_t){h.id, h.size};
        serial = h.id;
    }
}
void store_policy(lp_policy_t policy) {
    cfg = policy;
    if (!(cfg.flags & BUFFER_OFFLINE) && !snapshot.id && !manual)
        prefix = head = occupied = 0;
}
static bool append(const uint8_t *p, size_t n) {
    if (stream) {
        if (fwrite(p, 1, n, stream) != n)
            return false;
    } else {
        size_t pos = sizeof(flash_header_t) + active.size - used;
        size_t left = n;
        if (used) {
            unsigned k = left < 16 - used ? left : 16 - used;
            memcpy(tail + used, p, k);
            p += k;
            used += k;
            left -= k;
            if (used == 16) {
                if (esp_partition_write(flash, pos, tail, 16))
                    return false;
                used = 0;
                pos += 16;
            }
        }
        size_t aligned = left & ~(size_t)15;
        if (aligned && esp_partition_write(flash, pos, p, aligned))
            return false;
        if (left > aligned) {
            used = left - aligned;
            memcpy(tail, p + aligned, used);
        }
    }
    active.size += n;
    return true;
}
static bool finish(bool ok) {
    state.recording = false;
    space_checked = 0;
    if (ok && active.size <= header_size) {
        if (stream) {
            fclose(stream);
            stream = NULL;
            if (unlink(temp))
                return false;
        }
        return true;
    }
    if (stream) {
        char name[48];
        path(name, active.id);
        int err = fclose(stream);
        stream = NULL;
        ok = ok && !err && !rename(temp, name);
    } else if (ok) {
        flash_header_t h = {MAGIC, cfg.owner, active.id, active.size};
        if (used) {
            memset(tail + used, 0xff, 16 - used);
            ok = !esp_partition_write(flash, sizeof h + h.size - used, tail, 16);
        }
        ok = ok && !esp_partition_write(flash, 0, &h, sizeof h);
    }
    if (ok)
        files[count++] = active;
    failed = !ok;
    return ok;
}
bool store_ram_active(void) { return manual && !snapshot.id && state.recording; }
bool store_ram_manual(void) { return manual; }
uint32_t store_ram_used(void) { return prefix + occupied; }

static void freeze(void) {
    if (manual)
        state.recording = false;
    if (occupied)
        snapshot = (lp_file_t){next_id() | 0x80000000u, store_ram_used()};
    else {
        manual = false;
        prefix = head = 0;
    }
}
bool store_stop(void) {
    if (!state.recording)
        return false;
    if (!store_ram_active())
        return finish(true);
    freeze();
    return true;
}
static bool segment(void) {
    if (state.sd) {
        if (count > cfg.segments || !access(temp, F_OK))
            return false;
        if (count == cfg.segments && (!(cfg.flags & ROTATE) || !store_delete(files[0].id)))
            return false;
        stream = fopen(temp, "wb");
        if (!stream)
            return false;
        limit = cfg.segment_mib * MIB;
    } else {
        if (!state.flash || count || esp_partition_erase_range(flash, 0, flash->size))
            return false;
        limit = flash->size - sizeof(flash_header_t);
    }
    active = (lp_file_t){next_id(), 0};
    last_flush = used = 0;
    flushed = esp_timer_get_time();
    size_t n = lp_pcap_header(block, sizeof block, origin != 0);
    header_size = n;
    if (!n || !append(block, n))
        return finish(false);
    state.recording = true;
    return true;
}
bool store_start(int64_t now, int64_t utc) {
    if (state.recording || (occupied && !snapshot.id) || (state.sd && count > cfg.segments))
        return false;
    start = anchor = now;
    origin = utc;
    state.packets = state.bytes = state.drops = state.elapsed_s = pending_losses = 0;
    failed = !segment();
    return !failed;
}
bool store_start_ram(int64_t now, int64_t utc) {
    if (!capacity || state.recording || snapshot.id || occupied)
        return false;
    prefix = lp_pcap_header(ring, capacity, utc != 0);
    if (!prefix)
        return false;
    head = 0;
    ring_start = start = now;
    ring_origin = utc;
    manual = state.recording = true;
    state.packets = state.bytes = state.drops = state.elapsed_s = 0;
    return true;
}

// The PCAPNG section/interface prefix stays fixed. Offset zero in the data
// region always denotes the oldest complete enhanced packet block.
static void ring_copy(uint32_t offset, uint8_t *data, size_t length, bool write) {
    uint32_t span = capacity - prefix;
    uint32_t at = (head + offset) % span;
    size_t n = length < span - at ? length : span - at;
    if (write) {
        memcpy(ring + prefix + at, data, n);
        memcpy(ring + prefix, data + n, length - n);
    } else {
        memcpy(data, ring + prefix + at, n);
        memcpy(data + n, ring + prefix, length - n);
    }
}
static void buffer_frame(int64_t now, int64_t utc, const uint8_t *frame, size_t len, int8_t rssi,
                         uint32_t drops) {
    if (snapshot.id || !capacity)
        return;
    if (!prefix) {
        ring_start = now;
        ring_origin = utc;
        prefix = lp_pcap_header(ring, capacity, utc != 0);
        state.packets = state.bytes = state.elapsed_s = 0;
        state.drops = drops;
    }
    if (!prefix || now < ring_start)
        return;
    size_t n = lp_pcap_record(block, sizeof block, frame, len, ring_origin + now - ring_start,
                              CONFIG_LP_RX_FREQUENCY_MHZ, rssi, drops);
    uint32_t span = capacity - prefix;
    if (!n || n > span) {
        state.drops++;
        return;
    }
    while (occupied + n > span) {
        state.drops++;
        if (cfg.stop_full) {
            freeze();
            return;
        }
        uint8_t size[4];
        ring_copy(4, size, sizeof size, false);
        uint32_t oldest = word(size);
        if (oldest < 12 || oldest > occupied) {
            failed = true;
            freeze();
            return;
        }
        head = (head + oldest) % span;
        occupied -= oldest;
    }
    ring_copy(occupied, block, n, true);
    occupied += n;
    state.packets++;
    state.bytes += n;
    state.elapsed_s = (now - ring_start) / 1000000;
    if (cfg.stop_full && occupied == span)
        freeze();
}
void store_capture(int64_t now, const uint8_t *frame, size_t len, int8_t rssi, uint32_t dropped,
                   int64_t utc) {
    state.drops += dropped;
    if (!state.recording || store_ram_active()) {
        if (store_ram_active() || (cfg.flags & BUFFER_OFFLINE))
            buffer_frame(now, utc, frame, len, rssi, dropped);
        return;
    }
    if (now < anchor)
        return;
    pending_losses += dropped;
    size_t n = lp_pcap_record(block, sizeof block, frame, len, origin + now - anchor,
                              CONFIG_LP_RX_FREQUENCY_MHZ, rssi, pending_losses);
    if (!n) {
        state.drops++;
        pending_losses++;
        return;
    }
    if (active.size + n > limit) {
        if (!store_stop() || !state.sd)
            return;
        if (!segment()) {
            failed = true;
            return;
        }
        n = lp_pcap_record(block, sizeof block, frame, len, origin + now - anchor, CONFIG_LP_RX_FREQUENCY_MHZ,
                           rssi, pending_losses);
    }
    if (!append(block, n)) {
        finish(false);
        return;
    }
    pending_losses = 0;
    state.packets++;
    state.bytes += n;
}
void store_tick(int64_t now, bool connected) {
    if (reader && (!connected || now >= reader_until))
        close_reader();
    if (!manual && occupied && !snapshot.id &&
        (connected || (cfg.minutes && now - ring_start >= 60000000LL * cfg.minutes)))
        freeze();
    if (state.recording) {
        state.elapsed_s = (now - start) / 1000000;
        if (cfg.minutes && state.elapsed_s >= 60u * cfg.minutes)
            store_stop();
        else if (stream && active.size != last_flush && now - flushed >= 2000000) {
            if (fflush(stream) || fsync(fileno(stream)))
                finish(false);
            flushed = now;
            last_flush = active.size;
        }
    }
    if (state.sd && now < space_checked)
        return;
    space_checked = now + 10000000;
    state.free_kib = 0;
    if (state.sd) {
        uint64_t free_bytes, total;
        if (esp_vfs_fat_info(LP_STORE_ROOT, &total, &free_bytes) == ESP_OK)
            state.free_kib = free_bytes / 1024;
    } else if (state.flash && !count)
        state.free_kib = (flash->size - (state.recording && !store_ram_active() ? active.size : 0) - 16) / 1024;
}
lp_file_t store_file(unsigned i) { return i == 0 ? snapshot : (i <= count ? files[i - 1] : (lp_file_t){0}); }
bool store_read(uint32_t id, uint32_t offset, void *out, size_t length) {
    if (!id || !length)
        return false;
    for (unsigned i = 0; i <= count; i++) {
        lp_file_t file = store_file(i);
        if (file.id != id || offset > file.size || length > file.size - offset)
            continue;
        if (!i) {
            uint8_t *dst = out;
            if (offset < prefix) {
                size_t n = length < prefix - offset ? length : prefix - offset;
                memcpy(dst, ring + offset, n);
                offset += n;
                dst += n;
                length -= n;
            }
            if (length)
                ring_copy(offset - prefix, dst, length, false);
            return true;
        }
        if (!state.sd)
            return state.flash && !esp_partition_read(flash, 16 + offset, out, length);
        if (reader_id != id) {
            close_reader();
            char name[48];
            path(name, id);
            reader = fopen(name, "rb");
            if (!reader)
                return false;
            reader_id = id;
        }
        if ((offset != reader_pos && fseek(reader, offset, SEEK_SET)) ||
            fread(out, 1, length, reader) != length) {
            close_reader();
            return false;
        }
        reader_pos = offset + length;
        reader_until = esp_timer_get_time() + 2000000;
        if (reader_pos == file.size)
            close_reader();
        return true;
    }
    return false;
}
bool store_delete(uint32_t id) {
    if (!id)
        return false;
    space_checked = 0;
    if (id == reader_id)
        close_reader();
    if (id == snapshot.id) {
        snapshot = (lp_file_t){0};
        prefix = head = occupied = 0;
        manual = false;
        return true;
    }
    for (unsigned i = 0; i < count; i++)
        if (files[i].id == id) {
            if (state.sd) {
                char name[48];
                path(name, id);
                if (unlink(name))
                    return false;
            } else if (!state.flash || esp_partition_erase_range(flash, 0, flash->size))
                return false;
            --count;
            memmove(files + i, files + i + 1, (count - i) * sizeof(*files));
            return true;
        }
    return false;
}
lp_logger_ui_t store_status(void) { return state; }
bool store_failed(void) { return failed; }
uint32_t store_buffer_capacity(void) { return capacity; }
