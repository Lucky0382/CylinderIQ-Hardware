#pragma once
#include "sample_wire.hpp"
namespace ciq {
// Bench snapshot only: no ACK here, no durable storage or control authority.
struct TapSnapshot {
    bool sample_known=false,ambient_known=false,event_known=false;
    tapiq::SampleBatch sample{};
    tapiq::WireAmbient ambient{};
    tapiq::WireEvent event{};
    uint64_t sample_rx_ms=0,ambient_rx_ms=0,event_rx_ms=0;
    uint64_t gaps=0,abandoned=0,boot_changes=0,duplicates=0,conflicts=0;
};
class TapReceiver {
public:
    const TapSnapshot& snapshot()const{return view_;}
    bool sample(const tapiq::SamplePart& p,uint64_t received){
        const auto& b=p.batch;
        if(!tapiq::sample_header_valid(b)||!tapiq::valid_first(b.count,p.first))return false;
        const auto n=tapiq::part_count(b.count,p.first);
        for(uint8_t i=0;i<n;++i){
            const auto& reading=b.readings[p.first+i];
            if(!tapiq::reading_valid(b,reading))return false;
            for(uint8_t j=0;j<i;++j)if(reading.rom==b.readings[p.first+j].rom)return false;
        }
        if(b.boot<boot_)return false;
        if(b.boot>boot_){
            if(boot_){++view_.boot_changes;if(pending_>last_)++view_.abandoned;}
            boot_=b.boot;last_=pending_=0;assembly_.reset();view_.sample_known=false;
            if(view_.ambient_known&&view_.ambient.boot!=boot_)view_.ambient_known=false;
        }
        if(b.seq<last_||b.seq<pending_)return false;
        if(b.seq>pending_){
            if(pending_&&pending_>last_)++view_.abandoned;
            assembly_.reset();pending_=b.seq;
        }
        const auto r=assembly_.ingest(p);
        if(r==tapiq::AssemblyResult::duplicate){++view_.duplicates;return true;}
        if(r==tapiq::AssemblyResult::conflict){++view_.conflicts;return false;}
        if(r==tapiq::AssemblyResult::complete){
            const auto skipped=b.seq-last_-1;
            view_.gaps=skipped>UINT64_MAX-view_.gaps?UINT64_MAX:view_.gaps+skipped;
            last_=b.seq;
            view_.sample=*assembly_.complete();view_.sample_known=true;view_.sample_rx_ms=received;
            return true;
        }
        return r==tapiq::AssemblyResult::partial;
    }
    bool ambient(const tapiq::WireAmbient& a,uint64_t received){
        if(!tapiq::valid_ambient(a)||a.boot<boot_)return false;
        if(view_.ambient_known){
            const auto& p=view_.ambient;
            if(a.boot<p.boot||(a.boot==p.boot&&a.ms<p.ms))return false;
            if(a.boot==p.boot&&a.ms==p.ms){
                if(a.quality==p.quality&&a.temp_tenths==p.temp_tenths&&a.rh_tenths==p.rh_tenths){++view_.duplicates;return true;}
                ++view_.conflicts;return false;
            }
        }
        view_.ambient=a;view_.ambient_known=true;view_.ambient_rx_ms=received;return true;
    }
    bool event(const tapiq::WireEvent& e,uint64_t received){
        if(!tapiq::valid_event(e))return false;
        if(view_.event_known&&view_.event.key==e.key){
            if(view_.event.kind==e.kind&&view_.event.edge_ms==e.edge_ms){++view_.duplicates;return true;}
            ++view_.conflicts;return false;
        }
        // Older boot events are legitimate after reboot; no ordering inference.
        view_.event=e;view_.event_known=true;view_.event_rx_ms=received;return true;
    }
private:
    TapSnapshot view_{};tapiq::SampleAssembly assembly_{};
    uint64_t boot_=0,last_=0,pending_=0;
};
}
