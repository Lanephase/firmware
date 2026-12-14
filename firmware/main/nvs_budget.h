#pragma once
#include <stdbool.h>
#include <stddef.h>

// Leave ~16 KiB of writable entries for the BLE owner, bonds and system data.
// available_entries already excludes the NVS garbage-collection reserve.
enum { SYSTEM_RESERVE = 512, LAB_VAULT_LIMIT = 512 };
static inline bool lab_write_fits(size_t available, size_t bytes)
{
    // One namespace, blob index, and a chunk header per data entry in the
    // worst case. Budget the entire new copy before the old one is freed.
    if (!bytes || bytes > LAB_VAULT_LIMIT) return false;
    return available >= SYSTEM_RESERVE + 2 + 2 * ((bytes + 31) / 32);
}
