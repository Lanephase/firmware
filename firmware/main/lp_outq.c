#include "sdkconfig.h"
#include "lp_outq.h"
#include "platform.h"

bool lp_outq_init(lp_outq_t *queue, uint8_t capacity)
{
    queue->capacity = capacity;
    queue->free = xQueueCreate(capacity, sizeof(uint8_t));
    queue->control = xQueueCreate(capacity, sizeof(uint8_t));
    queue->capture = xQueueCreate(capacity, sizeof(uint8_t));
    if (!queue->free || !queue->control || !queue->capture) return false;
    for (uint8_t i = 0; i < capacity; ++i)
        if (xQueueSend(queue->free, &i, 0) != pdTRUE) return false;
    return true;
}

bool lp_outq_acquire(lp_outq_t *queue, bool control, uint8_t *slot)
{
    if (!control && uxQueueMessagesWaiting(queue->free) <= LP_OUTPUT_CONTROL_RESERVE) return false;
    return xQueueReceive(queue->free, slot, 0) == pdTRUE;
}

bool lp_outq_commit(lp_outq_t *queue, uint8_t slot, bool control)
{
    if (xQueueSend(control ? queue->control : queue->capture, &slot, 0) == pdTRUE) return true;
    lp_outq_release(queue, slot);
    return false;
}

bool lp_outq_take_control(lp_outq_t *queue, uint8_t *slot)
{
    return xQueueReceive(queue->control, slot, 0) == pdTRUE;
}

bool lp_outq_take_capture(lp_outq_t *queue, uint8_t *slot)
{
    return xQueueReceive(queue->capture, slot, 0) == pdTRUE;
}

bool lp_outq_take(lp_outq_t *queue, uint8_t *slot)
{
    return lp_outq_take_control(queue, slot) || lp_outq_take_capture(queue, slot);
}

/* The free list holds every slot, so returning one never waits. */
void lp_outq_release(lp_outq_t *queue, uint8_t slot) { (void)xQueueSend(queue->free, &slot, 0); }

uint32_t lp_outq_depth(const lp_outq_t *queue)
{
    if (!queue->free) return 0;
    const UBaseType_t free_slots = uxQueueMessagesWaiting(queue->free);
    return free_slots <= queue->capacity ? queue->capacity - (uint32_t)free_slots : 0;
}
