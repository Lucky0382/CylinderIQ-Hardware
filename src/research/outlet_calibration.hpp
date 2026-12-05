#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ciq {
enum class OutletPath : uint8_t { hot, cold };
enum class TrialUse : uint8_t { training, holdout, excluded };
// Times are on the S3 monotonic clock, aligned before submission.
// Zero threshold_ml means the volume at threshold was not measured separately.
struct OutletTrial {
    std::array<uint8_t,16> boot{};
    uint64_t event_id=0, outlet_id=0;
    uint32_t config_revision=0;
    OutletPath path=OutletPath::hot;
    TrialUse use=TrialUse::excluded;
    uint64_t start_ms=0, arrival_ms=0, stop_ms=0;
    uint32_t total_ml=0, threshold_ml=0;
    int32_t initial_mc=0, source_mc=0, threshold_mc=0;
    bool constant_flow=false, isolated_path=false, aligned=false;
};
struct OutletObservation {
    uint64_t outlet_id=0;
    uint32_t config_revision=0;
    OutletPath path=OutletPath::hot;
    uint64_t transit_ms=0;
    int32_t initial_mc=0, source_mc=0, threshold_mc=0;
    bool isolated_path=false, aligned=false;
};
inline bool temperature_range(int32_t t){return t>=-55000&&t<=125000;}
inline bool contrast(OutletPath p,int32_t initial,int32_t source,int32_t threshold){
    if(!temperature_range(initial)||!temperature_range(source)||!temperature_range(threshold))return false;
    return p==OutletPath::hot? initial<=threshold-2000&&source>=threshold+2000:
        p==OutletPath::cold&&initial>=threshold+2000&&source<=threshold-2000;
}
inline bool trial_valid(const OutletTrial& t){
    bool boot=false;for(auto b:t.boot)boot|=b!=0;
    return boot&&t.event_id&&t.outlet_id&&static_cast<unsigned>(t.path)<=1&&
        static_cast<unsigned>(t.use)<=2&&t.start_ms<t.arrival_ms&&t.arrival_ms<=t.stop_ms&&
        t.stop_ms-t.start_ms<=900000&&t.total_ml>0&&t.total_ml<=100000&&
        t.threshold_ml<=t.total_ml&&temperature_range(t.initial_mc)&&
        temperature_range(t.source_mc)&&temperature_range(t.threshold_mc);
}
inline double measured_rate(const OutletTrial& t){
    return trial_valid(t)?60.0*t.total_ml/(t.stop_ms-t.start_ms):NAN;
}
inline bool training_eligible(const OutletTrial& t){
    if(!trial_valid(t)||t.use!=TrialUse::training||!t.constant_flow||!t.isolated_path||!t.aligned||
       !t.threshold_ml||!contrast(t.path,t.initial_mc,t.source_mc,t.threshold_mc))return false;
    const double total=measured_rate(t);
    const double arrival=60.0*t.threshold_ml/(t.arrival_ms-t.start_ms);
    return total>0&&std::fabs(arrival-total)<=0.15*total;
}
constexpr size_t outlet_trial_capacity=64;
class OutletLedger {
public:
    size_t count()const{return count_;}
    const OutletTrial* at(size_t i)const{return i<count_?&trials_[i]:nullptr;}
    bool append(const OutletTrial& t){
        if(!trial_valid(t)||count_==outlet_trial_capacity)return false;
        for(size_t i=0;i<count_;++i)if(trials_[i].boot==t.boot&&trials_[i].event_id==t.event_id)return false;
        trials_[count_++]=t;return true;
    }
private:
    std::array<OutletTrial,outlet_trial_capacity> trials_{};
    size_t count_=0;
};
struct OutletPrediction {
    bool valid=false;
    size_t training_count=0;
    double lpm=NAN, effective_ml=NAN, min_trial_lpm=NAN,max_trial_lpm=NAN;
};
// Shadow estimate only. Fixed context tolerances are provisional. Never train
// on holdout or inferred arrival volumes; never extrapolate beyond transit range.
inline OutletPrediction predict_outlet(const OutletLedger& ledger,const OutletObservation& o){
    OutletPrediction r;
    if(!o.outlet_id||!o.transit_ms||!o.isolated_path||!o.aligned||
       !contrast(o.path,o.initial_mc,o.source_mc,o.threshold_mc))return r;
    std::array<uint32_t,outlet_trial_capacity> volumes{};
    uint64_t min_ms=UINT64_MAX,max_ms=0;
    double lo=INFINITY,hi=0;
    for(size_t i=0;i<ledger.count();++i){
        const auto& t=*ledger.at(i);
        if(!training_eligible(t)||t.outlet_id!=o.outlet_id||t.path!=o.path||
           t.config_revision!=o.config_revision||t.threshold_mc!=o.threshold_mc||
           std::abs(t.initial_mc-o.initial_mc)>2000||std::abs(t.source_mc-o.source_mc)>3000)continue;
        const auto ms=t.arrival_ms-t.start_ms;
        min_ms=std::min(min_ms,ms);max_ms=std::max(max_ms,ms);
        const double q=measured_rate(t);lo=std::min(lo,q);hi=std::max(hi,q);
        volumes[r.training_count++]=t.threshold_ml;
    }
    if(r.training_count<3||min_ms==max_ms||o.transit_ms<min_ms||o.transit_ms>max_ms)return r;
    std::sort(volumes.begin(),volumes.begin()+r.training_count);
    const size_t mid=r.training_count/2;
    const double median=r.training_count%2?volumes[mid]:0.5*(volumes[mid-1]+volumes[mid]);
    const double q=60.0*median/o.transit_ms;
    // Reject when the inverse-transit candidate falls outside the measured rate envelope.
    if(q<lo||q>hi)return r;
    r.valid=true;r.lpm=q;r.effective_ml=median;r.min_trial_lpm=lo;r.max_trial_lpm=hi;
    return r;
}
}
