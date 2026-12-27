#pragma once
/* NVS namespaces and keys of the shared 128 KiB partition. Keep every name
 * here so a factory reset and each owner module use the same strings. */

#define LP_NVS_OWNER_NAMESPACE "lp-owner"
#define LP_NVS_OWNER_PEER "peer-v1"

#define LP_NVS_SETTINGS_NAMESPACE "lp-control"
#define LP_NVS_SETTINGS_V1 "prefs-v1"
#define LP_NVS_SETTINGS_V2 "prefs-v2"
#define LP_NVS_SETTINGS_RESET "reset"

#define LP_NVS_LOG_PREFS "prefs1"
#define LP_NVS_LOG_NAMESPACE "lp-logger"
#define LP_NVS_UI_NAMESPACE "lp-ui"
#define LP_NVS_UI_OTA_CANDIDATE "ota-slot"

#define LP_NVS_LAB_NAMESPACE "lp_test"
#define LP_NVS_LAB_VAULT "vault1"

/* Signed licence. The issuer key is written once; a factory reset keeps all
 * three entries because the licence is bound to the device key. */
#define LP_NVS_LICENSE_NAMESPACE "lp-license"
#define LP_NVS_LICENSE_ISSUER "issuer-v1"
#define LP_NVS_LICENSE_DEVICE "device-v1"
#define LP_NVS_LICENSE_RECORD "record-v1"

#define LP_NVS_ACCESS_NAMESPACE "lp-access"
#define LP_NVS_ACCESS_RECORD "access-v1"
