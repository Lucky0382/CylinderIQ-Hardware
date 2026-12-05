#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
namespace ciq {
// ZCL Basic read used by TS0001_power setup. No actuator command.
constexpr std::array<uint16_t,6> tuya_basic_read{{4,0,1,5,7,0xfffe}};
struct ReportSpec {
    uint16_t cluster,attribute;
    uint8_t type;
    uint16_t min_s,max_s;
    uint64_t change; // raw ZCL units, not scaled engineering units
};
struct ReportingPlan {
    std::array<ReportSpec,5> records{{
        {0x0006,0x0000,0x10,1,10,0},
        {0x0b04,0x0505,0x21,5,60,5},
        {0x0b04,0x0508,0x21,5,10,50},
        {0x0b04,0x050b,0x29,5,10,10},
        {0x0702,0x0000,0x25,5,60,257}
    }};
};
inline bool valid_report(const ReportSpec& r) {
    if(!r.min_s||r.min_s>r.max_s||r.max_s>3600)return false;
    if(r.type==0x10)return r.change==0;
    if(r.type==0x21)return r.change>0&&r.change<0xffff;
    if(r.type==0x29)return r.change>0&&r.change<=0x7fff;
    if(r.type==0x25)return r.change>0&&r.change<0xffffffffffffULL;
    return false;
}
constexpr std::array<uint16_t,3> bind_clusters{{0x0006,0x0b04,0x0702}};
// One best-effort setup pass per device announcement / role assignment.
// Submitted != confirmed. Polling remains independent of this sequence.
struct SetupProgress {
    uint8_t next=0;
    uint64_t last_attempt_ms=0;
    bool attempted=false;
    bool due(uint64_t now) const {
        return next<8&&(!attempted||(now>=last_attempt_ms&&now-last_attempt_ms>=3000));
    }
    void submitted(uint64_t now) {
        if(next<8)++next;
        attempted=true;last_attempt_ms=now;
    }
};
}
