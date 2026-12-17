#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef uint32_t (*lp_tx_gate_t)(uint32_t length, int64_t now_us);
typedef int32_t (*lp_tx_submit_t)(void *packet);

/* The caller holds the radio lock. Use the same timestamp for the deadline
 * and DCC so an already expired request cannot consume a gate interval. */
static inline int32_t lp_tx_handoff(int64_t now_us, int64_t expiry_us, uint32_t length,
                                    int32_t expired_status, lp_tx_gate_t gate,
                                    lp_tx_submit_t submit, void *packet) {
    if (now_us >= expiry_us) return expired_status;
    if (gate) {
        const uint32_t status = gate(length, now_us);
        if (status) return (int32_t)status;
    }
    return submit(packet);
}
