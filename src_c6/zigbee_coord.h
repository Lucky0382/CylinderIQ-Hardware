// CylinderIQ Hub V2 — zigbee_coord.h (ESP32-C6)
// Zigbee 3.0 coordinator. Controls two MOES 20A smart switches
// directly — no Home Assistant, no middleware.

#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SWITCH_TOP    = 0,
    SWITCH_BOTTOM = 1,
    SWITCH_SHOWER = 2,
    SWITCH_BATH   = 3,
    SWITCH_COUNT  = 4,
} switch_id_t;

typedef struct {
    bool     paired;
    bool     on;
    bool     state_known;
    uint8_t  ieee[8];
    uint16_t short_addr;
    uint8_t  endpoint;
} zb_switch_t;

typedef struct {
    bool        open;
    switch_id_t target;
    uint8_t     remaining_s;
} zb_pair_state_t;

typedef struct {
    uint8_t ieee[8];
    uint16_t short_addr;
    uint64_t announced_ms;
    bool address_known;
} zb_discovered_t;
// Field order: relay, voltage, current, active power, cumulative energy.
typedef struct {
    bool known;
    int64_t raw;
    uint64_t sample_ms;
    uint32_t multiplier,divisor;
    double value; // NaN if unavailable/stale/unscaled
} zb_meter_field_t;
enum { ZB_ID_SELECTED, ZB_ID_LOCK_FAILED, ZB_ID_ADDRESS_MISMATCH, ZB_ID_SUBMITTED, ZB_ID_LAST_TSN, ZB_ID_BASIC_RESPONSES, ZB_ID_LAST_RESPONSE_STATUS, ZB_ID_BASIC_VARIABLES, ZB_ID_LAST_ATTR_STATUS, ZB_ID_BASIC_ATTRIBUTES, ZB_ID_LAST_ATTR_ID, ZB_ID_LAST_ATTR_TYPE, ZB_ID_LAST_ATTR_SIZE, ZB_ID_LAST_FIRST_BYTE, ZB_ID_ENDPOINT_REJECTED, ZB_ID_ADDRESS_REJECTED, ZB_ID_IEEE_REJECTED, ZB_ID_INVENTORY_REJECTED, ZB_ID_PARSER_ACCEPTED, ZB_ID_PARSER_REJECTED, ZB_ID_LAST_SRC_TYPE, ZB_ID_LAST_SRC_EP, ZB_ID_LAST_DST_EP, ZB_ID_CUSTOM_RECEIVED, ZB_ID_CUSTOM_SRC_TYPE, ZB_ID_CUSTOM_SRC_EP, ZB_ID_CUSTOM_DST_EP, ZB_ID_CUSTOM_HEADER_REJECTED, ZB_ID_CUSTOM_ADDRESS_REJECTED, ZB_ID_CUSTOM_ACCEPTED, ZB_ID_CUSTOM_DECODE_REJECTED, ZB_ID_CUSTOM_UNACCEPTED, ZB_ID_COUNT };
typedef struct {
    uint8_t ieee[8];
    bool address_known,model_verified;
    char manufacturer[33],model[33];
    uint64_t now_ms;
    zb_meter_field_t fields[5];
    uint32_t identity_diag[ZB_ID_COUNT];
} zb_metering_t;
bool zigbee_coord_metering(unsigned index,zb_metering_t* out,unsigned* total);
uint32_t zigbee_coord_meter_archive_drops(void);
unsigned zigbee_coord_inventory(unsigned offset,zb_discovered_t* out,unsigned limit,unsigned* total);
// Research role mapping, distinct from legacy slots; no relay actuation.
typedef struct {
    uint32_t revision;
    bool storage_ok;
    uint8_t upper[8],lower[8];
} zb_roles_t;
zb_roles_t zigbee_coord_roles_get(void);
// Return HTTP-compatible status: 200 saved, 400 invalid, 409 conflict, 503 unavailable.
int zigbee_coord_roles_set(uint32_t expected,const uint8_t upper[8],const uint8_t lower[8]);
int zigbee_coord_join_window(uint8_t seconds);
void            zigbee_coord_init(void);
void            zigbee_coord_permit_join(switch_id_t slot, uint8_t duration_s);
bool            zigbee_coord_switch_set(switch_id_t sw, bool on);
zb_switch_t     zigbee_coord_switch_get(switch_id_t sw);
zb_pair_state_t zigbee_coord_pair_state(void);
void            zigbee_coord_clear(switch_id_t sw);
void            zigbee_coord_get_network_info(uint16_t *pan_id, uint8_t *channel, bool *online);
void            zigbee_coord_reset_network(void);

#ifdef __cplusplus
}
#endif
