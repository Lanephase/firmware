#pragma once
/* Output slot queue shared by the USB and BLE transports.
 *
 * Each transport owns an array of slots. This queue hands out their indices:
 * a free list, plus one queue for control records and one for captures. The
 * consumer drains control records first. Captures may not take the last
 * LP_OUTPUT_CONTROL_RESERVE free slots, so a busy capture stream never blocks
 * a reply. The reserve check and the acquire are two steps, which is correct
 * only with a single producer: the Embassy executor task. */
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef struct {
    QueueHandle_t free, control, capture;
    uint8_t capacity;
} lp_outq_t;

/* Create the queues and mark every slot free. */
bool lp_outq_init(lp_outq_t *queue, uint8_t capacity);
/* Producer: take a free slot, honoring the control reserve for captures. */
bool lp_outq_acquire(lp_outq_t *queue, bool control, uint8_t *slot);
/* Producer: queue a filled slot. On failure the slot is free again. */
bool lp_outq_commit(lp_outq_t *queue, uint8_t slot, bool control);
/* Consumer: next control slot, or false without waiting. */
bool lp_outq_take_control(lp_outq_t *queue, uint8_t *slot);
/* Consumer: next capture slot, or false without waiting. */
bool lp_outq_take_capture(lp_outq_t *queue, uint8_t *slot);
/* Consumer: control first, then capture. */
bool lp_outq_take(lp_outq_t *queue, uint8_t *slot);
/* Consumer: return a slot to the free list. */
void lp_outq_release(lp_outq_t *queue, uint8_t slot);
/* Slots in use, for statistics. Zero before init. */
uint32_t lp_outq_depth(const lp_outq_t *queue);
