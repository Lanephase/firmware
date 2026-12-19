#include "lp_ble_internal.h"
#include "settings.h"

#include "host/ble_store.h"
#include "lp_nvs.h"
#include "nvs.h"

#define LP_BLE_MAX_BONDS 2

/* Host task only. */
static bool owner_store_ready;
static bool owner_valid;
static ble_addr_t owner;

bool lp_ble_owner_store_ready(void) { return owner_store_ready; }

bool lp_ble_owner_valid(void) { return owner_valid; }

bool lp_ble_owner_is(const ble_addr_t *peer)
{
    return owner_valid && ble_addr_cmp(&owner, peer) == 0;
}

int lp_ble_bond_count(void)
{
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int count = 0;
    return ble_store_util_bonded_peers(peers, &count, LP_BLE_MAX_BONDS) == 0 ? count : -1;
}

bool lp_ble_peer_bonded(const ble_addr_t *peer_id_addr)
{
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int num_peers = 0;
    if (ble_store_util_bonded_peers(peers, &num_peers, LP_BLE_MAX_BONDS) != 0) return false;
    for (int i = 0; i < num_peers; ++i) {
        if (ble_addr_cmp(&peers[i], peer_id_addr) == 0) return true;
    }
    return false;
}

esp_err_t lp_ble_owner_save(const ble_addr_t *peer)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LP_NVS_OWNER_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, LP_NVS_OWNER_PEER, peer, sizeof(*peer));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        owner = *peer;
        owner_valid = peer->type != UINT8_MAX;
    }
    return err;
}

static void load_owner(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LP_NVS_OWNER_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t length = sizeof(owner);
        err = nvs_get_blob(handle, LP_NVS_OWNER_PEER, &owner, &length);
        nvs_close(handle);
        if (err == ESP_OK) {
            owner_store_ready = length == sizeof(owner);
            owner_valid = owner_store_ready && owner.type != UINT8_MAX && lp_ble_peer_bonded(&owner);
            return;
        }
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) return;

    /* A single legacy bond has an unambiguous owner. Multiple bonds require
     * an explicit USB enrollment; never choose one by storage order. */
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, LP_BLE_MAX_BONDS) != 0) return;
    const ble_addr_t unowned = { .type = UINT8_MAX };
    owner_store_ready = lp_ble_owner_save(count == 1 ? &peers[0] : &unowned) == ESP_OK;
}

static int delete_other_bonds(const ble_addr_t *retained_peer)
{
    ble_addr_t peers[LP_BLE_MAX_BONDS];
    int num_peers = 0;
    int rc = ble_store_util_bonded_peers(peers, &num_peers, LP_BLE_MAX_BONDS);
    if (rc != 0) return rc;
    for (int i = 0; i < num_peers; ++i) {
        if (retained_peer == NULL || ble_addr_cmp(&peers[i], retained_peer) != 0) {
            rc = ble_store_util_delete_peer(&peers[i]);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

int lp_ble_owner_prune(void)
{
    return delete_other_bonds(owner_valid ? &owner : NULL);
}

void lp_ble_owner_open(void)
{
    if (lp_settings_forgetting()) {
        const ble_addr_t unowned = { .type = UINT8_MAX };
        owner_store_ready = delete_other_bonds(NULL) == 0 &&
                            lp_ble_owner_save(&unowned) == ESP_OK && lp_settings_forgot();
    } else {
        load_owner();
    }
}
