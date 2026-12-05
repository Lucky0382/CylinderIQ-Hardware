#pragma once
#include <cstdint>
#include <cmath>

namespace ciq {
constexpr uint32_t archive_schema=1;
enum RecordReason : uint16_t {
    initial=1, sample=2, flow_transition=4, model_transition=8,
    config_change=16, heartbeat=32, auxiliary_sample=64
};
enum RecordFlag : uint16_t {
    sensor_valid=1, estimate_valid=2, flow_known=4, flow_active=8,
    held=16, settling_timeout=32
};
// One coherent model snapshot, not a per-ROM raw scratchpad sample.
// Temperature values include configured sensor offsets. NaN = unavailable.
struct ArchiveRecord {
    uint64_t mono_ms, sample_ms, tundish_sample_ms, flow_edge_ms, flow_sequence;
    uint32_t sensor_revision;
    uint16_t reasons, flags;
    uint8_t phase;
    float temperature_c[4];
    float target_c, capacity_l, raw_l, gated_l, reference_35c_l;
    float comparison_raw_l[5], comparison_gated_l[5];
};
class ArchiveSampler {
public:
    uint16_t observe(const ArchiveRecord& r) {
        uint16_t reasons=0;
        if(!seen_)reasons=initial;
        else {
            if(r.sample_ms!=last_.sample_ms)reasons|=sample;
            if(r.tundish_sample_ms!=last_.tundish_sample_ms)reasons|=auxiliary_sample;
            constexpr uint16_t flow_mask=flow_known|flow_active;
            if(r.flow_sequence!=last_.flow_sequence||
               ((r.flags^last_.flags)&flow_mask))reasons|=flow_transition;
            if(r.phase!=last_.phase||((r.flags^last_.flags)&~flow_mask))
                reasons|=model_transition;
            if(r.sensor_revision!=last_.sensor_revision||
               r.target_c!=last_.target_c||r.capacity_l!=last_.capacity_l)
                reasons|=config_change;
            if(r.mono_ms>=last_.mono_ms&&r.mono_ms-last_.mono_ms>=30000)
                reasons|=heartbeat;
        }
        if(reasons) {seen_=true;last_=r;}
        return reasons;
    }
private:
    bool seen_=false;
    ArchiveRecord last_{};
};
}
