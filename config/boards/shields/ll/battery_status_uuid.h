/*
 * Shared UUIDs and constants for LL split battery + USB charging GATT service.
 */

#pragma once

#include <zephyr/bluetooth/uuid.h>

/* Service:        7a6d6b01-4c4c-4241-5454-000000000001 */
/* Characteristic: 7a6d6b01-4c4c-4241-5454-000000000002 */
#define LL_BATT_SVC_UUID_VAL \
    BT_UUID_128_ENCODE(0x7a6d6b01, 0x4c4c, 0x4241, 0x5454, 0x000000000001)
#define LL_BATT_CHAR_UUID_VAL \
    BT_UUID_128_ENCODE(0x7a6d6b01, 0x4c4c, 0x4241, 0x5454, 0x000000000002)

#define LL_BATT_SVC_UUID  BT_UUID_DECLARE_128(LL_BATT_SVC_UUID_VAL)
#define LL_BATT_CHAR_UUID BT_UUID_DECLARE_128(LL_BATT_CHAR_UUID_VAL)

#define LL_BATT_SIDE_LEFT  0
#define LL_BATT_SIDE_RIGHT 1
#define LL_BATT_UNKNOWN    0xFF
