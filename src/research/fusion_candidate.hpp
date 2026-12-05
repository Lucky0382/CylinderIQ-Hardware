#pragma once
#include "recovery_profile.hpp"
#include <cmath>
namespace ciq {
// V1: same manual-start-to-threshold basis as the measured training model.
// All time bounds are S3 monotonic milliseconds; duration is observed mains interval.
struct FusionInput {uint64_t transit_lo=0,transit_hi=0,duration_ms=0;};
struct FusionEstimate {bool valid=false;uint32_t min_ml=0,estimate_ml=0,max_ml=0,rate_milli_lpm=0;};
inline FusionEstimate fusion_estimate(const OutletLedger& training,OutletObservation observation,const FusionInput& input){
    FusionEstimate r;
    if(!input.transit_lo||input.transit_hi<input.transit_lo||input.transit_hi>900000||
       !input.duration_ms||input.duration_ms>900000)return r;
    observation.transit_ms=input.transit_lo;const auto fastest=predict_outlet(training,observation);
    observation.transit_ms=input.transit_hi;const auto slowest=predict_outlet(training,observation);
    observation.transit_ms=input.transit_lo+(input.transit_hi-input.transit_lo)/2;
    const auto midpoint=predict_outlet(training,observation);
    if(!fastest.valid||!slowest.valid||!midpoint.valid)return r;
    // Include empirical spread in separately measured effective arrival volumes.
    double min_effective=INFINITY,max_effective=0;
    for(size_t i=0;i<training.count();++i){
        const auto& t=*training.at(i);
        if(!training_eligible(t)||t.outlet_id!=observation.outlet_id||t.path!=observation.path||
           t.config_revision!=observation.config_revision||t.threshold_mc!=observation.threshold_mc||
           std::abs(t.initial_mc-observation.initial_mc)>2000||std::abs(t.source_mc-observation.source_mc)>3000)continue;
        min_effective=std::min(min_effective,double(t.threshold_ml));max_effective=std::max(max_effective,double(t.threshold_ml));
    }
    const double lo=min_effective*double(input.duration_ms)/double(input.transit_hi);
    const double hi=max_effective*double(input.duration_ms)/double(input.transit_lo);
    const double mid=midpoint.lpm*double(input.duration_ms)/60.0;
    if(!std::isfinite(lo)||!std::isfinite(hi)||lo<1||hi>100000||mid<lo||mid>hi||
       midpoint.lpm*1000<1||midpoint.lpm*1000>1000000)return r;
    r.min_ml=uint32_t(std::floor(lo));r.max_ml=uint32_t(std::ceil(hi));r.estimate_ml=uint32_t(std::lround(mid));
    r.rate_milli_lpm=uint32_t(std::lround(midpoint.lpm*1000));r.valid=true;return r;
}
struct FusionRecord {
    uint32_t lock_crc=0,min_ml=0,estimate_ml=0,max_ml=0,rate_milli_lpm=0;
    uint32_t tau_ms=0,profile_tau_ms=0,sensor_revision=0;
    int32_t ambient_mc=0,initial_mc=0,recovery_start_mc=0;
    uint64_t training_mask=0,transit_lo=0,transit_hi=0,flow_start=0,flow_stop=0;
    uint64_t arrival_first_seq=0,arrival_last_seq=0,recovery_first_seq=0,recovery_last_seq=0,model_first_seq=0,model_last_seq=0;
};
using FusionBytes=std::array<uint8_t,140>;
inline unsigned fusion_count(uint64_t mask){unsigned n=0;for(;mask;mask>>=1)n+=unsigned(mask&1);return n;}
inline bool fusion_valid(const FusionRecord& r){
    return r.min_ml&&r.min_ml<=r.estimate_ml&&r.estimate_ml<=r.max_ml&&r.max_ml<=100000&&
        r.rate_milli_lpm&&r.rate_milli_lpm<=1000000&&r.tau_ms>=1000&&r.tau_ms<=3600000&&
        r.profile_tau_ms>=1000&&r.profile_tau_ms<=3600000&&temperature_range(r.ambient_mc)&&
        temperature_range(r.initial_mc)&&temperature_range(r.recovery_start_mc)&&fusion_count(r.training_mask)>=3&&
        r.transit_lo&&r.transit_hi>=r.transit_lo&&r.transit_hi<=900000&&r.flow_stop>r.flow_start&&r.flow_stop-r.flow_start<=900000&&
        r.arrival_first_seq&&r.arrival_last_seq==r.arrival_first_seq+1&&r.recovery_first_seq>r.arrival_last_seq&&
        r.recovery_last_seq>=r.recovery_first_seq&&r.model_first_seq&&r.model_last_seq>=r.model_first_seq;
}
inline bool encode_fusion(const FusionRecord& r,FusionBytes& b){
    if(!fusion_valid(r))return false;
    b.fill(0);auto* p=b.data();p[0]='I';p[1]='Q';p[2]='F';p[3]=1;
    const uint32_t a[]={r.lock_crc,r.min_ml,r.estimate_ml,r.max_ml,r.rate_milli_lpm,r.tau_ms,r.profile_tau_ms,r.sensor_revision,uint32_t(r.ambient_mc),uint32_t(r.initial_mc),uint32_t(r.recovery_start_mc)};
    for(unsigned i=0;i<11;++i)outlet_put(p+4+i*4,a[i],4);
    const uint64_t t[]={r.training_mask,r.transit_lo,r.transit_hi,r.flow_start,r.flow_stop,r.arrival_first_seq,r.arrival_last_seq,r.recovery_first_seq,r.recovery_last_seq,r.model_first_seq,r.model_last_seq};
    for(unsigned i=0;i<11;++i)outlet_put(p+48+i*8,t[i],8);
    outlet_put(p+136,outlet_crc(p,136),4);return true;
}
inline bool decode_fusion(const uint8_t* p,size_t n,uint32_t crc,FusionRecord& out){
    if(!p||n!=140||p[0]!='I'||p[1]!='Q'||p[2]!='F'||p[3]!=1||outlet_get(p+4,4)!=crc||outlet_get(p+136,4)!=outlet_crc(p,136))return false;
    FusionRecord r;r.lock_crc=crc;
    uint32_t* a[]={&r.min_ml,&r.estimate_ml,&r.max_ml,&r.rate_milli_lpm,&r.tau_ms,&r.profile_tau_ms,&r.sensor_revision};
    for(unsigned i=0;i<7;++i)*a[i]=uint32_t(outlet_get(p+8+i*4,4));
    r.ambient_mc=outlet_signed(p+36);r.initial_mc=outlet_signed(p+40);r.recovery_start_mc=outlet_signed(p+44);
    uint64_t* t[]={&r.training_mask,&r.transit_lo,&r.transit_hi,&r.flow_start,&r.flow_stop,&r.arrival_first_seq,&r.arrival_last_seq,&r.recovery_first_seq,&r.recovery_last_seq,&r.model_first_seq,&r.model_last_seq};
    for(unsigned i=0;i<11;++i)*t[i]=outlet_get(p+48+i*8,8);
    if(!fusion_valid(r))return false;
    out=r;return true;
}
}
