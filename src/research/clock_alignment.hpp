#pragma once
#include "clock_math.hpp"
#include <algorithm>
#include <cstdint>
namespace ciq {
constexpr uint64_t clock_max_anchor_age_ms=300000;
constexpr uint64_t clock_min_drift_span_ms=60000;
constexpr int64_t clock_assumed_drift_ppm=200;
constexpr uint64_t clock_max_uncertainty_ms=100;
enum class AlignmentQuality:uint8_t {unavailable,stale,inconsistent,uncertain,valid};
inline const char* alignment_quality(AlignmentQuality q){
    switch(q){case AlignmentQuality::stale:return "stale";case AlignmentQuality::inconsistent:return "inconsistent";
    case AlignmentQuality::uncertain:return "uncertain";case AlignmentQuality::valid:return "valid";
    default:return "unavailable";}
}
struct Alignment {
    AlignmentQuality quality=AlignmentQuality::unavailable;
    uint64_t remote_ms=0,nearest_age_ms=0,first_seq=0,last_seq=0;
    unsigned matched=0,used=0;
    int64_t min_offset_ms=0,max_offset_ms=0;
    uint64_t min_s3_ms=0,max_s3_ms=0,estimate_s3_ms=0,uncertainty_ms=0;
    bool drift_known=false;
    double drift_min_ppm=0,drift_max_ppm=0,drift_estimate_ppm=0;
};
class AlignmentBuilder {
public:
    explicit AlignmentBuilder(uint64_t timestamp):remote_(timestamp){}
    // Caller must scope exchanges to the same S3 boot, remote device and remote boot.
    void add(uint64_t seq,const ClockExchange& x){
        ClockBounds bounds{};
        if(!seq||!clock_bounds(x,bounds)||remote_>uint64_t(INT64_MAX)/2)return;
        ++matched_;
        const uint64_t center=x.t1+(x.t2-x.t1)/2;
        const uint64_t age=remote_>=center?remote_-center:center-remote_;
        if(age>clock_max_anchor_age_ms)return;
        // Allow one additional ms for rate variation during the exchange.
        const int64_t expand=1+int64_t((age*uint64_t(clock_assumed_drift_ppm)+999999)/1000000);
        const int64_t lo=bounds.min_offset_ms-expand,hi=bounds.max_offset_ms+expand;
        if(!used_){
            lo_=lo;hi_=hi;nearest_=age;first_=last_=seq;
            earliest_=latest_={center,bounds.min_offset_ms-1,bounds.max_offset_ms+1};
        }else{
            lo_=std::max(lo_,lo);hi_=std::min(hi_,hi);nearest_=std::min(nearest_,age);
            first_=std::min(first_,seq);last_=std::max(last_,seq);
            if(center<earliest_.time)earliest_={center,bounds.min_offset_ms-1,bounds.max_offset_ms+1};
            if(center>latest_.time)latest_={center,bounds.min_offset_ms-1,bounds.max_offset_ms+1};
        }
        ++used_;
    }
    Alignment result()const{
        Alignment a;a.remote_ms=remote_;a.matched=matched_;a.used=used_;
        if(!matched_)return a;
        if(!used_){a.quality=AlignmentQuality::stale;return a;}
        a.nearest_age_ms=nearest_;a.first_seq=first_;a.last_seq=last_;
        if(lo_>hi_){a.quality=AlignmentQuality::inconsistent;return a;}
        // Rate interval is a diagnostic estimate, not a claim of a calibrated oscillator.
        const auto span=latest_.time-earliest_.time;
        if(span>=clock_min_drift_span_ms){
            const double scale=1000000.0/double(span);
            const double min_rate=(double(latest_.lo)-double(earliest_.hi))*scale;
            const double max_rate=(double(latest_.hi)-double(earliest_.lo))*scale;
            a.drift_min_ppm=std::max(-double(clock_assumed_drift_ppm),min_rate);
            a.drift_max_ppm=std::min(double(clock_assumed_drift_ppm),max_rate);
            if(a.drift_min_ppm>a.drift_max_ppm){a.quality=AlignmentQuality::inconsistent;return a;}
            a.drift_known=true;a.drift_estimate_ppm=(a.drift_min_ppm+a.drift_max_ppm)/2;
        }
        const int64_t lower=int64_t(remote_)+lo_,upper=int64_t(remote_)+hi_;
        if(upper<0){a.quality=AlignmentQuality::inconsistent;return a;}
        a.min_offset_ms=lo_;a.max_offset_ms=hi_;
        a.min_s3_ms=uint64_t(std::max(int64_t(0),lower));a.max_s3_ms=uint64_t(upper);
        const auto width=a.max_s3_ms-a.min_s3_ms;
        a.estimate_s3_ms=a.min_s3_ms+width/2;a.uncertainty_ms=width/2+width%2;
        a.quality=a.uncertainty_ms<=clock_max_uncertainty_ms?AlignmentQuality::valid:AlignmentQuality::uncertain;
        return a;
    }
private:
    struct RateAnchor{uint64_t time=0;int64_t lo=0,hi=0;};
    uint64_t remote_=0,nearest_=0,first_=0,last_=0;
    unsigned matched_=0,used_=0;
    int64_t lo_=0,hi_=0;
    RateAnchor earliest_{},latest_{};
};
}
