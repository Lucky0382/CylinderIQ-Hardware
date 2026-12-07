#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "sensors.h"
#ifdef __cplusplus
extern "C" {
#endif
#define CIQ_COMPARISON_COUNT 5
typedef struct {
    float hot_outlet,cylinder_inlet,mains_supply,tundish;
    bool leak_wet,leak_alert,tundish_alert,leak_known;
    int leak_adc;
    uint64_t leak_count,leak_last_ms,live_sample_ms;
    float tundish_surge_delta;
    bool flow_known,flow_active,held,settling_timeout;
    uint64_t flow_edge_ms,flow_sequence,sample_ms;
    bool flow_raw_high;
    uint64_t flow_raw_samples,flow_raw_edges;
    uint32_t sensor_revision;
    int phase; // 0 idle, 1 flowing, 2 settling, 3 flow_unknown
    float flow_rate_lpm;
    float snapshot_usable,actual_usable_litres,ha_reference_litres;
    float usable_litres,hot_pct,showers_remaining,baths_remaining,recovery_min,cost_pence;
    float target_c,capacity_l;
    float comparison_target_c[CIQ_COMPARISON_COUNT];
    float comparison_raw_l[CIQ_COMPARISON_COUNT];
    float comparison_gated_l[CIQ_COMPARISON_COUNT];
    bool valid,initialized;
} calc_result_t;
void calc_init(void);
void calc_run(void); // single periodic task owner
calc_result_t calc_get(void);
#ifdef __cplusplus
}
#endif
