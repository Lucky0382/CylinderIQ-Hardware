#pragma once
#include "calibration_session.hpp"
#include <algorithm>
#include <array>
namespace ciq {
// Per measured training session, immutable feature evidence, not a draw estimate.
struct RecoveryEvidence {
    uint32_t lock_crc=0,tau_ms=0,r2_ppm=0,samples=0;
    int32_t ambient_mc=0,start_mc=0,end_mc=0;
    uint64_t first_leaf_ms=0,last_leaf_ms=0,first_sample_seq=0,last_sample_seq=0;
    uint64_t flow_start_ms=0,flow_stop_ms=0,flow_start_seq=0,flow_stop_seq=0;
    uint64_t model_first_seq=0,model_last_seq=0;
    uint32_t sensor_revision=0;
};
using RecoveryBytes=std::array<uint8_t,120>;
inline bool recovery_valid(const RecoveryEvidence& e){
    return e.tau_ms>=1000&&e.tau_ms<=3600000&&e.r2_ppm>=900000&&e.r2_ppm<=1000000&&e.samples>=4&&
        temperature_range(e.ambient_mc)&&temperature_range(e.start_mc)&&temperature_range(e.end_mc)&&
        e.last_leaf_ms>e.first_leaf_ms&&e.last_leaf_ms-e.first_leaf_ms>=20000&&e.last_leaf_ms-e.first_leaf_ms<=120000&&
        e.first_sample_seq&&e.last_sample_seq>=e.first_sample_seq&&e.last_sample_seq-e.first_sample_seq+1==e.samples&&
        e.flow_stop_ms>e.flow_start_ms&&e.flow_start_seq&&e.flow_stop_seq==e.flow_start_seq+1&&
        e.model_first_seq&&e.model_last_seq>=e.model_first_seq;
}
inline bool encode_recovery(const RecoveryEvidence& e,RecoveryBytes& b){
    if(!recovery_valid(e))return false;
    b.fill(0);auto* p=b.data();p[0]='I';p[1]='Q';p[2]='R';p[3]=1;
    const uint32_t values[]={e.lock_crc,e.tau_ms,e.r2_ppm,e.samples,uint32_t(e.ambient_mc),uint32_t(e.start_mc),uint32_t(e.end_mc)};
    for(unsigned i=0;i<7;++i)outlet_put(p+4+i*4,values[i],4);
    const uint64_t times[]={e.first_leaf_ms,e.last_leaf_ms,e.first_sample_seq,e.last_sample_seq,e.flow_start_ms,e.flow_stop_ms,
        e.flow_start_seq,e.flow_stop_seq,e.model_first_seq,e.model_last_seq};
    for(unsigned i=0;i<10;++i)outlet_put(p+32+i*8,times[i],8);
    outlet_put(p+112,e.sensor_revision,4);outlet_put(p+116,outlet_crc(p,116),4);return true;
}
inline bool decode_recovery(const uint8_t* p,size_t n,uint32_t lock_crc,RecoveryEvidence& out){
    if(!p||n!=120||p[0]!='I'||p[1]!='Q'||p[2]!='R'||p[3]!=1||outlet_get(p+4,4)!=lock_crc||outlet_get(p+116,4)!=outlet_crc(p,116))return false;
    RecoveryEvidence e;e.lock_crc=lock_crc;e.tau_ms=uint32_t(outlet_get(p+8,4));e.r2_ppm=uint32_t(outlet_get(p+12,4));e.samples=uint32_t(outlet_get(p+16,4));
    e.ambient_mc=outlet_signed(p+20);e.start_mc=outlet_signed(p+24);e.end_mc=outlet_signed(p+28);
    uint64_t* times[]={&e.first_leaf_ms,&e.last_leaf_ms,&e.first_sample_seq,&e.last_sample_seq,&e.flow_start_ms,&e.flow_stop_ms,
        &e.flow_start_seq,&e.flow_stop_seq,&e.model_first_seq,&e.model_last_seq};
    for(unsigned i=0;i<10;++i)*times[i]=outlet_get(p+32+i*8,8);
    e.sensor_revision=uint32_t(outlet_get(p+112,4));
    if(!recovery_valid(e))return false;
    out=e;return true;
}
struct RecoverySummary {unsigned count=0;uint32_t median_ms=0,min_ms=0,max_ms=0;bool valid=false;};
class RecoveryAggregate {
public:
    void add(uint32_t tau){if(n_<values_.size()&&tau>=1000&&tau<=3600000)values_[n_++]=tau;}
    RecoverySummary result(){
        RecoverySummary r;r.count=n_;if(!n_)return r;
        std::sort(values_.begin(),values_.begin()+n_);
        r.min_ms=values_[0];r.max_ms=values_[n_-1];r.median_ms=(values_[(n_-1)/2]+values_[n_/2])/2;
        // Repeatability screen, not a statistical confidence interval.
        r.valid=n_>=3&&uint64_t(r.max_ms-r.min_ms)*100<=uint64_t(r.median_ms)*30;return r;
    }
private:
    std::array<uint32_t,outlet_trial_capacity> values_{};unsigned n_=0;
};
}
