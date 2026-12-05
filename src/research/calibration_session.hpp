#pragma once
#include "outlet_calibration.hpp"
#include "tap_event_ledger.hpp"
#include "../../src_c6/research/sample_wire.hpp"
#include "outlet_codec.hpp"
namespace ciq {
struct CalibrationOrigin {Ieee ieee{};uint64_t boot=0,id=0;};
inline bool same_origin(const CalibrationOrigin& a,const CalibrationOrigin& b){return a.ieee==b.ieee&&a.boot==b.boot&&a.id==b.id;}
struct CalibrationLock {
    CalibrationOrigin origin{};
    std::array<uint8_t,8> rom{};
    OutletTrial trial{}; // total and threshold volumes MUST be zero at lock
    uint64_t arrival_leaf_ms=0;
    uint64_t start_leaf_ms=0,stop_leaf_ms=0;
    uint32_t uncertainty_ms=0;
    uint32_t predicted_ml=0; // zero = no valid prediction
    uint32_t predicted_rate_milli_lpm=0;
    uint32_t training_count=0;
};
struct CalibrationTruth {uint32_t total_ml=0,threshold_ml=0;};
inline bool calibration_lock_valid(const CalibrationLock& l){
    const auto& t=l.trial;
    auto candidate=t;candidate.total_ml=1;
    return valid_ieee(l.origin.ieee)&&l.origin.boot&&l.origin.id&&
        tapiq::wire_rom_valid(l.rom)&&trial_valid(candidate)&&
        t.config_revision&&t.total_ml==0&&t.threshold_ml==0&&
        l.start_leaf_ms<l.arrival_leaf_ms&&l.arrival_leaf_ms<=l.stop_leaf_ms&&
        l.uncertainty_ms<=100&&t.aligned&&
        ((l.predicted_ml==0)==(l.predicted_rate_milli_lpm==0))&&
        l.training_count<=outlet_trial_capacity&&
        (!l.predicted_ml||(t.use==TrialUse::holdout&&l.training_count>=3&&l.predicted_ml<=100000&&l.predicted_rate_milli_lpm<=1000000));
}
inline bool calibration_truth_valid(const CalibrationTruth& m){return m.total_ml&&m.total_ml<=100000&&m.threshold_ml<=m.total_ml;}
inline OutletTrial measured_trial(const CalibrationLock& l,const CalibrationTruth& m){
    auto t=l.trial;t.total_ml=m.total_ml;t.threshold_ml=m.threshold_ml;return t;
}
inline bool compatible_mapping(const CalibrationLock& a,const CalibrationLock& b){
    if(a.trial.config_revision!=b.trial.config_revision)return true;
    const bool same_path=a.trial.outlet_id==b.trial.outlet_id&&a.trial.path==b.trial.path;
    const bool same_sensor=a.origin.ieee==b.origin.ieee&&a.rom==b.rom;
    return same_path==same_sensor;
}
// Explicit fixed width codec; reserved bytes validated. No native struct ABI on flash.
using CalibrationBytes=std::array<uint8_t,156>;
inline bool encode_calibration(const CalibrationLock& l,CalibrationBytes& b){
    if(!calibration_lock_valid(l))return false;
    b.fill(0);auto* p=b.data();p[0]='I';p[1]='Q';p[2]='C';p[3]=1;
    std::copy(l.origin.ieee.begin(),l.origin.ieee.end(),p+4);outlet_put(p+12,l.origin.boot,8);outlet_put(p+20,l.origin.id,8);
    std::copy(l.rom.begin(),l.rom.end(),p+28);const auto& t=l.trial;
    std::copy(t.boot.begin(),t.boot.end(),p+36);outlet_put(p+52,t.event_id,8);outlet_put(p+60,t.outlet_id,8);
    outlet_put(p+68,t.config_revision,4);p[72]=uint8_t(t.path);p[73]=uint8_t(t.use);p[74]=(t.constant_flow?1:0)|(t.isolated_path?2:0)|(t.aligned?4:0);
    outlet_put(p+76,t.start_ms,8);outlet_put(p+84,t.arrival_ms,8);outlet_put(p+92,t.stop_ms,8);
    outlet_put(p+100,uint32_t(t.initial_mc),4);outlet_put(p+104,uint32_t(t.source_mc),4);outlet_put(p+108,uint32_t(t.threshold_mc),4);
    outlet_put(p+112,l.start_leaf_ms,8);outlet_put(p+120,l.arrival_leaf_ms,8);outlet_put(p+128,l.stop_leaf_ms,8);
    outlet_put(p+136,l.uncertainty_ms,4);outlet_put(p+140,l.predicted_ml,4);outlet_put(p+144,l.predicted_rate_milli_lpm,4);outlet_put(p+148,l.training_count,4);
    outlet_put(p+152,outlet_crc(p,152),4);return true;
}
inline bool decode_calibration(const uint8_t* p,size_t n,CalibrationLock& out){
    if(!p||n!=156||p[0]!='I'||p[1]!='Q'||p[2]!='C'||p[3]!=1||p[75]||(p[74]&~7u)||outlet_get(p+152,4)!=outlet_crc(p,152))return false;
    CalibrationLock l;auto& t=l.trial;
    std::copy_n(p+4,8,l.origin.ieee.begin());l.origin.boot=outlet_get(p+12,8);l.origin.id=outlet_get(p+20,8);std::copy_n(p+28,8,l.rom.begin());
    std::copy_n(p+36,16,t.boot.begin());t.event_id=outlet_get(p+52,8);t.outlet_id=outlet_get(p+60,8);t.config_revision=uint32_t(outlet_get(p+68,4));
    t.path=static_cast<OutletPath>(p[72]);t.use=static_cast<TrialUse>(p[73]);t.constant_flow=p[74]&1;t.isolated_path=p[74]&2;t.aligned=p[74]&4;
    t.start_ms=outlet_get(p+76,8);t.arrival_ms=outlet_get(p+84,8);t.stop_ms=outlet_get(p+92,8);
    t.initial_mc=outlet_signed(p+100);t.source_mc=outlet_signed(p+104);t.threshold_mc=outlet_signed(p+108);
    l.start_leaf_ms=outlet_get(p+112,8);l.arrival_leaf_ms=outlet_get(p+120,8);l.stop_leaf_ms=outlet_get(p+128,8);
    l.uncertainty_ms=uint32_t(outlet_get(p+136,4));l.predicted_ml=uint32_t(outlet_get(p+140,4));l.predicted_rate_milli_lpm=uint32_t(outlet_get(p+144,4));l.training_count=uint32_t(outlet_get(p+148,4));
    if(!calibration_lock_valid(l))return false;
    out=l;return true;
}
using TruthBytes=std::array<uint8_t,16>;
inline TruthBytes encode_truth(const CalibrationTruth& m,uint32_t lock_crc){
    TruthBytes b{};outlet_put(b.data(),m.total_ml,4);outlet_put(b.data()+4,m.threshold_ml,4);outlet_put(b.data()+8,lock_crc,4);outlet_put(b.data()+12,outlet_crc(b.data(),12),4);return b;
}
inline bool decode_truth(const uint8_t* p,size_t n,uint32_t lock_crc,CalibrationTruth& m){
    if(!p||n!=16||outlet_get(p+8,4)!=lock_crc||outlet_get(p+12,4)!=outlet_crc(p,12))return false;
    CalibrationTruth t{uint32_t(outlet_get(p,4)),uint32_t(outlet_get(p+4,4))};if(!calibration_truth_valid(t))return false;m=t;return true;
}
}
