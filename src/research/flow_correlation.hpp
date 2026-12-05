#pragma once
#include "archive_record.hpp"
#include <cstdint>
namespace ciq {
constexpr uint64_t flow_match_tolerance_ms=2000;
constexpr uint64_t flow_max_snapshot_gap_ms=35000;
enum class FlowQuality:uint8_t {unavailable,insufficient,gap,mismatch,additional_flow,matched};
inline const char* flow_quality(FlowQuality q){
    switch(q){case FlowQuality::insufficient:return "insufficient";case FlowQuality::gap:return "gap";
    case FlowQuality::mismatch:return "mismatch";case FlowQuality::additional_flow:return "additional_flow";
    case FlowQuality::matched:return "matched";default:return "unavailable";}
}
struct FlowMatch {
    FlowQuality quality=FlowQuality::unavailable;
    uint64_t start_ms=0,stop_ms=0,start_seq=0,stop_seq=0,first_archive_seq=0,last_archive_seq=0;
    uint32_t sensor_revision=0;
};
class FlowCorrelation {
public:
    FlowCorrelation(uint64_t start,uint64_t stop,uint64_t recovery_end):start_(start),stop_(stop),end_(recovery_end){}
    void add(uint64_t seq,const ArchiveRecord& r){
        if(done_||!seq)return;
        const uint64_t from=start_>flow_match_tolerance_ms?start_-flow_match_tolerance_ms:0;
        const bool known=(r.flags&flow_known)!=0,active=(r.flags&flow_active)!=0;
        if(!begun_&&r.mono_ms<=from){
            prev_=r;prev_seq_=seq;have_=true;return;
        }
        if(!begun_){
            begun_=true;
            if(!have_||!((prev_.flags&flow_known)!=0)||((prev_.flags&flow_active)!=0)||
               from-prev_.mono_ms>flow_max_snapshot_gap_ms){fail(FlowQuality::insufficient);return;}
            result_.first_archive_seq=prev_seq_;result_.sensor_revision=prev_.sensor_revision;
        }
        if(!have_||seq!=prev_seq_+1||r.mono_ms<prev_.mono_ms||r.mono_ms-prev_.mono_ms>flow_max_snapshot_gap_ms||
           !known||r.sensor_revision!=result_.sensor_revision||r.flow_sequence<prev_.flow_sequence){fail(FlowQuality::gap);return;}
        const bool was_active=(prev_.flags&flow_active)!=0;
        if(active!=was_active){
            if(r.flow_sequence!=prev_.flow_sequence+1||(r.flow_edge_ms<prev_.mono_ms&&prev_.mono_ms-r.flow_edge_ms>100)||
               r.flow_edge_ms>r.mono_ms){fail(FlowQuality::gap);return;}
            if(r.flow_edge_ms<=end_){
                if(active){
                    if(result_.start_seq){fail(FlowQuality::additional_flow);return;}
                    if(distance(r.flow_edge_ms,start_)>flow_match_tolerance_ms){fail(FlowQuality::mismatch);return;}
                    result_.start_ms=r.flow_edge_ms;result_.start_seq=r.flow_sequence;
                }else{
                    if(!result_.start_seq||result_.stop_seq||distance(r.flow_edge_ms,stop_)>flow_match_tolerance_ms){fail(FlowQuality::mismatch);return;}
                    result_.stop_ms=r.flow_edge_ms;result_.stop_seq=r.flow_sequence;
                }
            }
        }else if(r.flow_sequence!=prev_.flow_sequence){fail(FlowQuality::gap);return;}
        result_.last_archive_seq=seq;
        if(r.mono_ms>=end_){
            done_=true;
            result_.quality=result_.start_seq&&result_.stop_seq&&result_.stop_ms>result_.start_ms?
                FlowQuality::matched:FlowQuality::mismatch;
        }
        prev_=r;prev_seq_=seq;have_=true;
    }
    FlowMatch result()const{
        auto r=result_;if(!done_)r.quality=FlowQuality::insufficient;return r;
    }
private:
    static uint64_t distance(uint64_t a,uint64_t b){return a>=b?a-b:b-a;}
    void fail(FlowQuality q){result_.quality=q;done_=true;}
    uint64_t start_,stop_,end_,prev_seq_=0;
    bool have_=false,begun_=false,done_=false;
    ArchiveRecord prev_{};FlowMatch result_{};
};
}
