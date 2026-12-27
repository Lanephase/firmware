#include "lp_access.h"
#include <stdlib.h>
#include "lp_logger.h"
#include "lp_store.h"
#include "lp_controls.h"
#include "lp_media.h"
#include "lp_ble.h"
#include "usb_link.h"
#include "lp_nvs.h"
#include "nvs.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "psa/crypto.h"
#include "sdkconfig.h"
#include <stdatomic.h>
#include <string.h>

enum { STATUS = 1, SYNC, POLICY, START, STOP, LIST, READ, HASH, DELETE_FILE, USB_OPEN, USB_CLOSE, START_RAM, TOGGLE };
enum { OK, PENDING, INVALID, UNAVAILABLE };
typedef struct {
    lp_policy_t policy;
    int16_t zone, next_zone;
    uint32_t transition;
    uint8_t peer[7], bound;
} prefs_t;
typedef struct {
    uint32_t epoch;
    int64_t received;
    uint8_t n, data[24];
} request_t;
typedef struct {
    int64_t mono;
    uint16_t n;
    int8_t rssi;
    uint8_t bytes[CONFIG_LP_MAX_PACKET_BYTES];
} frame_t;
static prefs_t prefs;
static uint8_t source;
static int64_t delta, synced;
static uint16_t uncertainty;
static bool rtc_error;
static QueueHandle_t commands, available, frames;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static lp_logger_ui_t view;
static uint8_t response[LP_LOG_REPLY_MAX], work[LP_LOG_REPLY_MAX];
static size_t size;
static uint32_t session;
static atomic_bool ready, enabled;
static atomic_uint losses;
static uint8_t scratch[2048];
static int64_t utc(int64_t mono) { return source ? mono + delta : 0; }
static int16_t zone(int64_t at) {
    return prefs.transition && at / 1000000 >= prefs.transition ? prefs.next_zone : prefs.zone;
}
static void put(unsigned offset, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        work[offset + i] = (uint8_t)(v >> (i * 8));
}
static uint64_t get(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}
static bool valid(lp_policy_t p) {
    return p.owner && p.flags <= 7 && p.stop_full <= 1 && p.segment_mib >= 1 && p.segment_mib <= LP_LOG_MAXFILEMIB &&
           p.segments >= 1 && p.segments <= LP_LOG_MAXFILES && p.minutes <= 1440;
}
static bool save(prefs_t p) {
    if (!memcmp(&p, &prefs, sizeof p))
        return true;
    nvs_handle_t h;
    if (nvs_open(LP_NVS_LOG_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
        return false;
    bool ok = !nvs_set_blob(h, LP_NVS_LOG_PREFS, &p, sizeof p) && !nvs_commit(h);
    nvs_close(h);
    if (ok)
        prefs = p;
    return ok;
}
static void load(void) {
    nvs_handle_t h;
    if (nvs_open(LP_NVS_LOG_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof prefs;
        bool ok = !nvs_get_blob(h, LP_NVS_LOG_PREFS, &prefs, &n) && n == sizeof prefs && valid(prefs.policy);
        nvs_close(h);
        if (ok)
            return;
    }
    prefs = (prefs_t){0};
    save((prefs_t){.policy = {.owner = esp_random() | 1,
                              .segment_mib = LP_LOG_DEFAULTFILEMIB,
                              .segments = LP_LOG_DEFAULTFILES}});
}
// Read the committed BLE identity, not the current private advertising address.
// A USB-authorized change of owner can occur without a reboot or settings reset.
static bool bind_owner(uint32_t epoch) {
    static uint32_t bound_epoch;
    static bool checked;
    if (checked && epoch == bound_epoch)
        return true;
    nvs_handle_t h;
    uint8_t peer[sizeof prefs.peer];
    size_t n = sizeof peer;
    if (nvs_open(LP_NVS_OWNER_NAMESPACE, NVS_READONLY, &h) != ESP_OK)
        return false;
    bool ok = !nvs_get_blob(h, LP_NVS_OWNER_PEER, peer, &n) && n == sizeof peer && peer[0] != UINT8_MAX;
    nvs_close(h);
    if (!ok || !lp_ble_session_ready(epoch))
        return false;
    prefs_t update = prefs;
    bool changed = prefs.bound && memcmp(peer, prefs.peer, sizeof peer);
    if (changed || !prefs.policy.owner) {
        update = (prefs_t){.policy = {.owner = esp_random() | 1,
                                      .segment_mib = LP_LOG_DEFAULTFILEMIB,
                                      .segments = LP_LOG_DEFAULTFILES}};
        if (update.policy.owner == prefs.policy.owner)
            update.policy.owner ^= 2;
    }
    memcpy(update.peer, peer, sizeof peer);
    update.bound = 1;
    bool reopen = update.policy.owner != prefs.policy.owner;
    if (!save(update))
        return false;
    if (reopen) {
        enabled = false;
        store_init(prefs.policy);
        losses = 0;
    }
    checked = true;
    bound_epoch = epoch;
    return true;
}
static bool sync_time(const uint8_t *p, int64_t received) {
    int64_t at = get(p, 6) * 1000;
    prefs_t update = prefs;
    update.zone = (int16_t)get(p + 8, 2);
    update.transition = get(p + 10, 4);
    update.next_zone = (int16_t)get(p + 14, 2);
    if (at < 1577836800000000LL || at >= 4102444800000000LL || update.zone < -840 || update.zone > 840 ||
        update.next_zone < -840 || update.next_zone > 840 ||
        (update.transition && update.transition < at / 1000000) || !save(update))
        return false;
    uncertainty = get(p + 6, 2);
    delta = at - received;
    synced = received;
    source = 2;
#if LP_LOG_RTC
    rtc_error = !lp_media_rtc_write((utc(esp_timer_get_time()) + 500000) / 1000000);
#endif
    return true;
}
static void refresh(int64_t now) {
    lp_logger_ui_t s = store_status();
    if (store_ram_active() || (!s.recording && !store_file(0).id && store_ram_used())) {
        s.ram = true;
        s.free_kib = (store_buffer_capacity() - store_ram_used()) / 1024;
    }
    if (source) {
        int64_t mins = utc(now) / 60000000 + zone(utc(now));
        s.clock_valid = true;
        s.hour = (mins / 60) % 24;
        s.minute = mins % 60;
    }
    enabled = s.recording || ((prefs.policy.flags & BUFFER_OFFLINE) &&
                              !lp_ble_session_ready(lp_ble_epoch()) && !store_file(0).id);
    portENTER_CRITICAL(&mux);
    view = s;
    portEXIT_CRITICAL(&mux);
}
static size_t status(int64_t now) {
    lp_logger_ui_t s = store_status();
    work[5] = s.sd | (s.flash << 1) | (s.recording << 2) | (store_failed() << 3) | (rtc_error << 4);
#if LP_LOG_RTC
    work[5] |= 32;
#endif
#if LP_LOG_SD
    work[5] |= 64;
#endif
    work[5] |= 128; // Optional authenticated USB reads
    work[6] = source;
    work[7] = prefs.policy.flags;
    work[8] = prefs.policy.segment_mib;
    work[9] = prefs.policy.segments;
    put(10, prefs.policy.minutes, 2);
    put(12, zone(utc(now)), 2);
    put(14, uncertainty, 2);
    put(16, source == 2 ? (now - synced) / 1000000 : UINT32_MAX, 4);
    put(20, utc(now), 8);
    put(28, now, 8);
    put(36, s.packets, 4);
    put(40, s.bytes, 4);
    put(44, s.drops, 4);
    put(48, s.free_kib, 4);
    put(52, s.elapsed_s, 4);
    put(56, store_buffer_capacity(), 4);
    return 60;
}
static size_t ram_status(int64_t now) {
    status(now);
    work[60] = prefs.policy.stop_full | (store_ram_active() << 1) |
               (store_ram_manual() << 2) | (!!store_file(0).id << 3);
    put(61, store_ram_used(), 4);
    return 65;
}
static bool configure(const uint8_t *p, bool extended) {
    prefs_t next = prefs;
    lp_policy_t policy = {prefs.policy.owner, p[0], p[1], p[2], extended ? p[5] : prefs.policy.stop_full, get(p + 3, 2)};
    if (!valid(policy) || store_status().recording || !policy.owner ||
        (store_status().sd && store_file(policy.segments + 1).id) ||
        ((policy.flags & BUFFER_OFFLINE) && !store_buffer_capacity()))
        return false;
#if !LP_LOG_SD
    if (policy.flags & (AUTO_SD | ROTATE))
        return false;
#endif
    next.policy = policy;
    if (!save(next))
        return false;
    store_policy(policy);
    return true;
}
static void drain(void) {
    frame_t *f;
    for (int i = 0; i < 4 && xQueueReceive(frames, &f, 0); i++) {
        if (enabled && (store_status().recording || !lp_ble_session_ready(lp_ble_epoch())))
            store_capture(f->mono, f->bytes, f->n, f->rssi, atomic_exchange(&losses, 0), utc(f->mono));
        xQueueSend(available, &f, 0);
    }
}
static bool digest(uint32_t id, uint32_t epoch) {
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    uint32_t bytes = 0;
    for (unsigned i = 0; i <= 64; i++)
        if (store_file(i).id == id)
            bytes = store_file(i).size;
    if (!bytes || psa_hash_setup(&op, PSA_ALG_SHA_256) != PSA_SUCCESS)
        return false;
    for (uint32_t pos = 0; pos < bytes;) {
        size_t n = bytes - pos > sizeof scratch ? sizeof scratch : bytes - pos;
        if (!lp_ble_session_ready(epoch) || !store_read(id, pos, scratch, n) ||
            psa_hash_update(&op, scratch, n) != PSA_SUCCESS)
            goto error;
        pos += n;
        drain();
        if (!(pos % 65536))
            vTaskDelay(1);
    }
    size_t n;
    if (psa_hash_finish(&op, work + 5, 32, &n) == PSA_SUCCESS && n == 32)
        return true;
error:
    psa_hash_abort(&op);
    return false;
}
// Only the storage worker touches the grant, scratch and output buffers.
// The bearer token is scoped to one completed file and one bonded connection.
#define USB_LOG_CHUNK (CONFIG_LP_MAX_PACKET_BYTES < 2048 ? CONFIG_LP_MAX_PACKET_BYTES : 2048)
static struct {
    uint32_t epoch, file, bytes;
    int64_t expires;
    uint8_t token[16];
} grant;
static uint8_t encoded_log[LP_ENCODED_MAX];
extern size_t lp_encode_usb_log(uint8_t *out, size_t cap, uint32_t id, uint32_t offset, const uint8_t *data,
                                size_t len);

static atomic_bool usb_pending;
void lp_logger_usb_read(const uint8_t request[24]) {
    uint32_t epoch = lp_ble_epoch();
    if (!ready || !lp_ble_session_ready(epoch) || atomic_exchange(&usb_pending, true))
        return;
    request_t r = {.epoch = epoch, .n = 24};
    memcpy(r.data, request, 24);
    if (!xQueueSend(commands, &r, 0))
        usb_pending = false;
}

static bool usb_granted(request_t r, int64_t now) {
    if (!grant.file || grant.epoch != r.epoch || now >= grant.expires || !lp_ble_session_ready(r.epoch))
        return false;
    unsigned diff = 0;
    for (unsigned i = 0; i < sizeof grant.token; i++)
        diff |= r.data[i + 8] ^ grant.token[i];
    return diff == 0;
}

static void usb_read(request_t r) {
    uint32_t id = get(r.data, 4), pos = get(r.data + 4, 4);
    if (!usb_granted(r, esp_timer_get_time()) || pos >= grant.bytes || !lp_usb_connected())
        return;
    size_t n = grant.bytes - pos;
    if (n > USB_LOG_CHUNK)
        n = USB_LOG_CHUNK;
    if (!store_read(grant.file, pos, scratch, n))
        n = 0;
    size_t written = lp_encode_usb_log(encoded_log, sizeof encoded_log, id, pos, scratch, n);
    if (written && usb_granted(r, esp_timer_get_time()) && lp_usb_emit(encoded_log, written, true))
        grant.expires = esp_timer_get_time() + 10000000;
}

static size_t process(request_t r) {
    static const uint8_t lengths[] = {0, 4, 20, 9, 4, 4, 5, 14, 8, 8, 8, 4, 4, 4};
    const uint8_t *p = r.data + 4;
    uint8_t op = r.data[1];
    memcpy(work, r.data, 4);
    work[4] = INVALID;
    bool extended = (op == STATUS && r.n == 5 && p[0] == 1) || (op == POLICY && r.n == 10);
    if (op > TOGGLE || (!extended && r.n != lengths[op]))
        return 5;
    work[4] = OK;
    uint32_t id = get(p, 4);
    int64_t now = esp_timer_get_time();
    switch (op) {
    case STATUS:
        return extended ? ram_status(r.received) : status(r.received);
    case START_RAM:
        if (store_start_ram(now, utc(now)))
            return ram_status(now);
        break;
    case SYNC:
        if (sync_time(p, r.received))
            return status(esp_timer_get_time());
        break;
    case POLICY:
        if (lp_access_ble_allowed(r.epoch) && configure(p, extended))
            return extended ? ram_status(now) : status(now);
        break;
    case TOGGLE:
        if (!store_status().recording && !store_file(0).id && store_ram_used())
            store_tick(now, true); // Preserve pending offline data before a local recording.
        op = store_status().recording ? STOP : START; // local button
        /* fall through */
    case START:
    case STOP:
        if (op == START ? store_start(now, utc(now)) : store_stop())
            return status(now);
        break;
    case LIST: {
        unsigned pos = 5;
        for (unsigned i = p[0]; i <= 64 && i < p[0] + 50; i++) {
            lp_file_t f = store_file(i);
            if (!f.id)
                continue;
            put(pos, f.id, 4);
            put(pos + 4, f.size, 4);
            pos += 8;
        }
        return pos;
    }
    case READ: {
        unsigned n = get(p + 8, 2);
        if (n <= sizeof work - 5 && store_read(id, get(p + 4, 4), work + 5, n))
            return n + 5;
        break;
    }
    case HASH:
        if (digest(id, r.epoch))
            return 37;
        break;
    case USB_OPEN:
        memset(&grant, 0, sizeof grant);
        if (!id || !lp_usb_connected() || !digest(id, r.epoch))
            break;
        for (unsigned i = 0; i <= 64; i++) {
            lp_file_t f = store_file(i);
            if (f.id != id || !f.size)
                continue;
            grant.file = id;
            grant.bytes = f.size;
            grant.epoch = r.epoch;
            grant.expires = esp_timer_get_time() + 10000000;
            esp_fill_random(grant.token, sizeof grant.token);
            memcpy(work + 37, grant.token, 16);
            put(53, USB_LOG_CHUNK, 2);
            return 55;
        }
        break;
    case USB_CLOSE:
        memset(&grant, 0, sizeof grant);
        return 5;
    case DELETE_FILE:
        if (grant.file == id)
            memset(&grant, 0, sizeof grant);
        if (store_delete(id))
            return 5;
        break;
    default:
        break;
    }
    work[4] = UNAVAILABLE;
    return 5;
}
static void worker(void *arg) {
    (void)arg;
    load();
    lp_media_init();
    int64_t seconds;
    if (lp_media_rtc_read(&seconds) && seconds >= 1577836800 && seconds < 4102444800LL) {
        source = 1;
        delta = seconds * 1000000 - esp_timer_get_time();
        uncertainty = UINT16_MAX;
    }
    store_init(prefs.policy);
    int64_t now = esp_timer_get_time(), tick = 0;
    if (store_status().sd && (prefs.policy.flags & AUTO_SD))
        store_start(now, utc(now));
    refresh(now);
    ready = true;
    for (;;) {
        now = esp_timer_get_time();
        if (now >= tick) {
            uint32_t current = lp_ble_epoch();
            bool connected = lp_ble_session_ready(current);
            if (grant.file && (!connected || current != grant.epoch || now >= grant.expires))
                memset(&grant, 0, sizeof grant);
            if (connected)
                bind_owner(current);
            store_tick(now, connected);
            tick = now + 250000;
            refresh(now);
        }
        drain();
        request_t r;
        if (!xQueueReceive(commands, &r, 1))
            continue;
        if (r.n == 24) {
            usb_pending = false;
            usb_read(r);
            continue;
        }
        bool local = r.data[1] == TOGGLE;
        if (!local && !lp_ble_session_ready(r.epoch)) {
            portENTER_CRITICAL(&mux);
            if (session == r.epoch)
                size = 0;
            portEXIT_CRITICAL(&mux);
            continue;
        }
        drain();
        size_t n;
        if (!local && !bind_owner(r.epoch)) {
            memcpy(work, r.data, 4);
            work[4] = UNAVAILABLE;
            n = 5;
        } else {
            if (!local)
                store_tick(esp_timer_get_time(), true);
            n = process(r);
        }
        refresh(esp_timer_get_time());
        if (!local) {
            portENTER_CRITICAL(&mux);
            if (session == r.epoch) {
                memcpy(response, work, n);
                size = n;
            }
            portEXIT_CRITICAL(&mux);
        }
    }
}
void lp_logger_init(void) {
    commands = xQueueCreate(2, sizeof(request_t));
    available = xQueueCreate(4, sizeof(frame_t *));
    frames = xQueueCreate(4, sizeof(frame_t *));
    if (!commands || !frames || !available)
        return;
    for (int i = 0; i < 4; i++) {
        frame_t *f = malloc(sizeof *f);
        if (!f)
            break;
        xQueueSend(available, &f, 0);
    }
    if (uxQueueMessagesWaiting(available))
        xTaskCreate(worker, "lp_log", 6144, NULL, 3, NULL);
}
void lp_logger_capture(const uint8_t *frame, size_t length, int8_t rssi) {
    if (!enabled || !length || length > CONFIG_LP_MAX_PACKET_BYTES)
        return;
    frame_t *f;
    if (!xQueueReceive(available, &f, 0)) {
        losses++;
        return;
    }
    f->mono = esp_timer_get_time();
    f->n = length;
    f->rssi = rssi;
    memcpy(f->bytes, frame, length);
    xQueueSend(frames, &f, 0);
}
bool lp_logger_request(uint32_t epoch, const uint8_t *p, size_t n) {
    if (!ready || n < 4 || n > 20 || p[0] != 1 || !p[1] || p[1] >= TOGGLE)
        return false;
    request_t r = {.epoch = epoch, .n = n, .received = esp_timer_get_time()};
    memcpy(r.data, p, n);
    portENTER_CRITICAL(&mux);
    bool busy = session == epoch && size == 5 && response[4] == PENDING;
    if (!busy) {
        session = epoch;
        size = 5;
        memcpy(response, p, 4);
        response[4] = PENDING;
    }
    portEXIT_CRITICAL(&mux);
    if (busy)
        return false;
    if (xQueueSend(commands, &r, 0))
        return true;
    portENTER_CRITICAL(&mux);
    size = 0;
    portEXIT_CRITICAL(&mux);
    return false;
}
size_t lp_logger_reply(uint32_t epoch, uint8_t *out) {
    portENTER_CRITICAL(&mux);
    size_t n = session == epoch ? size : 0;
    memcpy(out, response, n);
    portEXIT_CRITICAL(&mux);
    return n;
}
bool lp_logger_ui(lp_logger_ui_t *out) {
    if (!ready || !out)
        return false;
    portENTER_CRITICAL(&mux);
    *out = view;
    portEXIT_CRITICAL(&mux);
    return true;
}
bool lp_logger_toggle(void) {
    lp_logger_ui_t s;
    if (!lp_logger_ui(&s) || (!s.recording && !s.sd && (!s.flash || !s.free_kib)))
        return false;
    request_t r = {.n = 4, .data = {1, TOGGLE}};
    return xQueueSend(commands, &r, 0);
}
