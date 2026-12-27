#pragma once
#include <stdbool.h>
#include <stdint.h>

// Seven public words. No stack, key, device identity or panic text on the wire.
typedef struct {
    uint32_t step, error, free_bytes, largest, minimum, line, count;
} lp_fault_t;
typedef struct { uint32_t valid; lp_fault_t fault; uint32_t check; } lp_retained_t;
_Static_assert(sizeof(lp_fault_t) == 28, "CTG1 boot fault layout");

static inline uint32_t lp_fault_check(lp_fault_t value) {
    const unsigned char *p = (const unsigned char *)&value;
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < sizeof(value); i++) hash = (hash ^ p[i]) * 16777619u;
    return hash;
}
static inline bool lp_fault_valid(const volatile lp_retained_t *slot) {
    return slot->valid == 0x4c504631 && slot->fault.count != 0 &&
           slot->check == lp_fault_check(slot->fault);
}
static inline void lp_fault_write(volatile lp_retained_t *slot, lp_fault_t value) {
    value.count = lp_fault_valid(slot) ? slot->fault.count : 0;
    if (value.count < UINT32_MAX) value.count++;
    slot->valid = 0;
    slot->fault = value;
    slot->check = lp_fault_check(value);
    slot->valid = 0x4c504631;
}
