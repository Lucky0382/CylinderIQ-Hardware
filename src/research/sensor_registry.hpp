#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <limits>
#include <cstring>

namespace ciq {
using Rom = std::array<uint8_t,8>;
constexpr size_t registry_capacity = 32;
enum class Role : uint8_t { unassigned, hot_outlet, cylinder_inlet, mains_supply, tundish,
    cylinder_upper, cylinder_middle, cylinder_lower, pre_nrv, post_nrv, ambient,
    tap_hot, tap_cold, waste_trap, custom };
enum class Quality : uint8_t { missing, awaiting_sample, valid, stale, crc_error, disabled, invalid };
inline bool valid_rom(const Rom& r) {
    if (r[0] != 0x28) return false;
    uint8_t crc=0;
    for(size_t i=0;i<7;++i) {
        uint8_t b=r[i];
        for(unsigned bit=0;bit<8;++bit) {
            const bool mix=(crc^b)&1;
            crc >>= 1;
            if(mix) crc ^= 0x8c;
            b >>= 1;
        }
    }
    return crc==r[7];
}
struct Sensor {
    Rom rom{};
    Role role=Role::unassigned;
    bool present=false, enabled=true, logging=true;
    bool has_sample=false;
    double offset_c=0, raw_c=0;
    uint64_t sample_ms=0;
    uint32_t interval_ms=1000, errors=0;
    Quality last_quality=Quality::awaiting_sample;
    std::array<char,32> name{};
    std::array<char,32> location{};
};
// Single owner only: callers serialize discovery, reads and config writes.
// No implied persistence: configuration must be committed by the NVS adapter.
class SensorRegistry {
public:
    size_t count() const {return n_;}
    const Sensor* at(size_t i) const {return i<n_?&entries_[i]:nullptr;}
    const Sensor* find(const Rom& r) const {
        for(size_t i=0;i<n_;++i) if(entries_[i].rom==r) return &entries_[i];
        return nullptr;
    }
    const Sensor* assigned(Role role) const {
        if(role==Role::unassigned || role==Role::custom) return nullptr;
        for(size_t i=0;i<n_;++i) if(entries_[i].role==role) return &entries_[i];
        return nullptr;
    }
    // Apply only a completed successful bus scan. Missing assignments remain
    // reserved; newly discovered sensors are always unassigned.
    bool discover(const Rom* roms,size_t count) {
        if(count && !roms) return false;
        if(count>registry_capacity) return false;
        SensorRegistry next=*this;
        for(size_t i=0;i<next.n_;++i) next.entries_[i].present=false;
        for(size_t i=0;i<count;++i) {
            if(!valid_rom(roms[i])) return false;
            Sensor* s=next.mutable_find(roms[i]);
            if(!s) {
                if(next.n_==registry_capacity) return false;
                s=&next.entries_[next.n_++];
                s->rom=roms[i];
            }
            const Sensor* old=find(roms[i]);
            if(!old || !old->present) {s->has_sample=false;s->last_quality=Quality::awaiting_sample;}
            s->present=true;
        }
        for(size_t i=0;i<next.n_;++i) if(!next.entries_[i].present) {
            next.entries_[i].has_sample=false;
            next.entries_[i].last_quality=Quality::missing;
        }
        *this=next;
        return true;
    }
    // Restore a configuration record without claiming the device is connected.
    bool restore(const Rom& r, Role role, bool enabled, bool logging,
                 double offset, uint32_t interval, const char* name, const char* location) {
        if(!valid_rom(r) || find(r) || n_==registry_capacity ||
           static_cast<unsigned>(role)>static_cast<unsigned>(Role::custom) || assigned(role) ||
           !std::isfinite(offset) || std::fabs(offset)>10 || interval<1000 || interval>3600000 ||
           !name || !location || std::strlen(name)>=32 || std::strlen(location)>=32) return false;
        auto& s=entries_[n_++];
        s=Sensor{};s.rom=r;s.role=role;s.enabled=enabled;s.logging=logging;
        s.offset_c=offset;s.interval_ms=interval;s.last_quality=Quality::missing;
        std::memcpy(s.name.data(),name,std::strlen(name)+1);
        std::memcpy(s.location.data(),location,std::strlen(location)+1);
        return true;
    }
    bool label(const Rom& r,const char* name,const char* location) {
        Sensor* s=mutable_find(r);
        if(!s || !name || !location || std::strlen(name)>=32 || std::strlen(location)>=32) return false;
        s->name.fill(0);s->location.fill(0);
        std::memcpy(s->name.data(),name,std::strlen(name));
        std::memcpy(s->location.data(),location,std::strlen(location));
        return true;
    }
    // Only remove absent, unassigned entries, by explicit commissioning action.
    bool forget(const Rom& r) {
        for(size_t i=0;i<n_;++i) if(entries_[i].rom==r) {
            if(entries_[i].present || entries_[i].role!=Role::unassigned) return false;
            for(size_t j=i+1;j<n_;++j) entries_[j-1]=entries_[j];
            entries_[--n_]=Sensor{};
            return true;
        }
        return false;
    }
    void invalidate_all() {
        for(size_t i=0;i<n_;++i) {entries_[i].has_sample=false;entries_[i].last_quality=Quality::invalid;}
    }
    bool assign(const Rom& r,Role role) {
        Sensor* s=mutable_find(r);
        if(!s || static_cast<unsigned>(role)>static_cast<unsigned>(Role::custom)) return false;
        const Sensor* existing=assigned(role);
        if(existing && existing!=s) return false;
        s->role=role;
        return true;
    }
    bool configure(const Rom& r,bool enabled,bool logging,double offset,uint32_t interval) {
        Sensor* s=mutable_find(r);
        if(!s || !std::isfinite(offset) || std::fabs(offset)>10 || interval<1000 || interval>3600000) return false;
        if(s->enabled!=enabled) {s->has_sample=false;s->last_quality=Quality::awaiting_sample;}
        s->enabled=enabled;s->logging=logging;s->offset_c=offset;s->interval_ms=interval;
        return true;
    }
    bool record(const Rom& r,double c,uint64_t ms,bool crc_ok) {
        Sensor* s=mutable_find(r);
        if(!s || !s->present || !s->enabled) return false;
        if(!crc_ok || !std::isfinite(c) || c < -55 || c > 125 || (s->has_sample && ms<=s->sample_ms)) {
            if(s->errors<std::numeric_limits<uint32_t>::max()) ++s->errors;
            s->last_quality=crc_ok?Quality::invalid:Quality::crc_error;
            return false;
        }
        s->raw_c=c;s->sample_ms=ms;s->has_sample=true;s->last_quality=Quality::valid;
        return true;
    }
    static Quality quality(const Sensor& s,uint64_t now,uint64_t max_age) {
        if(!s.enabled) return Quality::disabled;
        if(!s.present) return Quality::missing;
        if(s.last_quality!=Quality::valid) return s.last_quality;
        if(!s.has_sample) return Quality::awaiting_sample;
        if(now<s.sample_ms || now-s.sample_ms>max_age) return Quality::stale;
        return Quality::valid;
    }
private:
    Sensor* mutable_find(const Rom& r) {
        for(size_t i=0;i<n_;++i) if(entries_[i].rom==r) return &entries_[i];
        return nullptr;
    }
    std::array<Sensor,registry_capacity> entries_{};
    size_t n_=0;
};
}
