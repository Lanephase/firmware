#pragma once
/* Shared by the BLE translation units. Not part of the transport API (lp_ble.h).
 *
 * lp_ble.c       GAP, GATT, pairing and enrollment on the NimBLE host task.
 * lp_ble_owner.c The persistent owner record and the bond store. Host task only.
 * lp_ble_tx.c    The notification stream: output slots and their sender task. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "host/ble_hs.h"
#include "lp_ble.h"

#define LP_BLE_INVALID_CONN_HANDLE 0xffffu

/* lp_ble.c: link state, readable from any task. */
uint16_t lp_ble_conn_handle(void);
uint16_t lp_ble_tx_value_handle(void);

/* lp_ble_owner.c. Every function runs on the NimBLE host task. */
/* Load the owner record, or apply a pending "forget pairing" request. */
void lp_ble_owner_open(void);
/* The owner record was read or written successfully. */
bool lp_ble_owner_store_ready(void);
/* An owner is enrolled and still bonded. */
bool lp_ble_owner_valid(void);
/* peer is the enrolled owner. */
bool lp_ble_owner_is(const ble_addr_t *peer);
/* Record peer as the owner. */
esp_err_t lp_ble_owner_save(const ble_addr_t *peer);
/* Delete every bond except the owner's (all bonds without an owner). */
int lp_ble_owner_prune(void);
bool lp_ble_peer_bonded(const ble_addr_t *peer);
/* Number of bonds, or -1 if the store cannot be read. */
int lp_ble_bond_count(void);

/* lp_ble_tx.c */
/* Create the output queue. Before the NimBLE host starts. */
bool lp_ble_tx_init(void);
/* Start the sender task. */
bool lp_ble_tx_start(void);
/* Wake the sender: new output, freed mbufs or a changed session. */
void lp_ble_tx_wake(void);
/* Fill the stream counters and queue fields of out. */
void lp_ble_tx_stats(lp_ble_stats_t *out);
