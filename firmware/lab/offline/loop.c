#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
typedef struct { uint8_t group, state, left; } signal_t;
typedef struct { int32_t lat, lon; uint8_t speed, bicycle; } mobile_t;
typedef struct { signal_t signals[6]; mobile_t mobile[6]; uint8_t active; } snapshot_t;
static const snapshot_t timeline[] = {
#include "timeline.inc"
};
_Static_assert(sizeof(timeline)/sizeof(*timeline) == 900, "Expected 15 minutes");
typedef struct {
    unsigned tick, cycles, started, cleared, transitions;
    uint8_t active;
} replay_t;

static bool step(replay_t *run, char *line, size_t capacity) {
    unsigned tick = run->tick;
    const snapshot_t *current = &timeline[tick], *previous = &timeline[(tick + 899) % 900];
    uint8_t start = current->active & ~run->active;
    uint8_t clear = run->active & ~current->active;
    unsigned bikes = 0, speed = 0;
    for (unsigned i = 0; i < 6; i++) {
        const signal_t *a = &current->signals[i], *b = &previous->signals[i];
        if (!a->group || a->group != b->group || !a->left) return false;
        if (b->left == 1) {
            unsigned next = b->state == 3 ? 4 : b->state == 4 ? 5 : b->state == 5 ? 7 : 3;
            if (a->state != next) return false;
            run->transitions++;
        } else if (a->state != b->state || a->left + 1 != b->left) return false;
        const mobile_t *m = &current->mobile[i];
        if (m->lat < 520000000 || m->lat > 530000000 || m->lon < 90000000 || m->lon > 100000000) return false;
        speed += m->speed;
        bikes += m->bicycle;
    }
    if (bikes != 1 || current->active > 31) return false;
    run->started += __builtin_popcount(start);
    run->cleared += __builtin_popcount(clear);
    run->active = current->active;
    int n = snprintf(line, capacity,
        "OFFLINE cycle=%u t=%u cars=5 bikes=%u avg_kmh=%u signals=%u,%u,%u,%u,%u,%u active=%02x start=%02x clear=%02x\n",
        run->cycles, tick, bikes, speed/6, current->signals[0].state, current->signals[1].state,
        current->signals[2].state, current->signals[3].state, current->signals[4].state,
        current->signals[5].state, current->active, start, clear);
    run->tick = (tick + 1) % 900;
    if (!run->tick) run->cycles++;
    return n > 0 && (size_t)n < capacity;
}

#ifdef ESP_PLATFORM
#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
void app_main(void) {
    usb_serial_jtag_driver_config_t usb = {.rx_buffer_size=128, .tx_buffer_size=512};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
    replay_t run = {0};
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        char line[192];
        if (!step(&run, line, sizeof line)) abort();
        if (usb_serial_jtag_is_connected())
            usb_serial_jtag_write_bytes(line, strlen(line), pdMS_TO_TICKS(40));
        xTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
    }
}
#else
int main(void) {
    replay_t run = {0};
    char line[192];
    for (unsigned i=0; i<90000; i++) {
        if (!step(&run, line, sizeof line)) return 1;
    }
    printf("cycles=%u starts=%u clears=%u transitions=%u\n", run.cycles, run.started, run.cleared, run.transitions);
    return !(run.cycles == 100 && !run.tick && run.started == run.cleared+1 && run.transitions == 28800);
}
#endif
