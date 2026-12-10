#pragma once
#include "archive_record.hpp"
#include "research_thermal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace ciq {
constexpr uint64_t energy_max_gap_ms=3000;
constexpr double water_kwh_per_l_kelvin=4.186/3600.0; // rho approximated as 1 kg/L
struct SourceBracket {bool valid=false;uint64_t lower_ms=0,upper_ms=0,first_seq=0,last_seq=0;};
struct TransitBracket {bool valid=false;uint64_t lower_ms=0,upper_ms=0;};
inline TransitBracket propagation(const SourceBracket& upstream,uint64_t downstream_lo,uint64_t downstream_hi){
    if(!upstream.valid||upstream.upper_ms<upstream.lower_ms||downstream_hi<downstream_lo||downstream_lo<=upstream.upper_ms)return {};
    return {true,downstream_lo-upstream.upper_ms,downstream_hi-upstream.lower_ms};
}
struct DrawHeat {
    bool valid=false;double mean_delta_c=NAN,mean_inlet_c=NAN,mean_outlet_c=NAN;
    double min_sample_delta_c=NAN,max_sample_delta_c=NAN;
    double kwh=NAN,min_proxy_kwh=NAN,max_proxy_kwh=NAN;
    uint64_t first_seq=0,last_seq=0;
};
struct EnergyVolume {bool valid=false;double litres=NAN;};
inline EnergyVolume energy_equivalent_l(double kwh,double target,double reference){
    if(!std::isfinite(kwh)||kwh<0||!temperature_ok(target)||!temperature_ok(reference)||target-reference<2)return {};
    return {true,kwh/(water_kwh_per_l_kelvin*(target-reference))};
}
class DrawEnergy {
public:
    DrawEnergy(uint64_t start,uint64_t stop,uint32_t revision,double threshold):start_(start),stop_(stop),revision_(revision),threshold_(threshold){}
    void add(uint64_t archive_seq,const ArchiveRecord& r){
        if(done_||bad_||!archive_seq||start_>=stop_)return;
        // Use coherent conversion timestamps only, not repeated held samples.
        if(r.mono_ms<start_&&start_-r.mono_ms>energy_max_gap_ms*2)return;
        if(r.mono_ms>stop_&&r.mono_ms-stop_>energy_max_gap_ms*2){done_=true;return;}
        if(r.sensor_revision!=revision_){bad_=true;return;}
        if(!(r.flags&sensor_valid)||r.sample_ms>r.mono_ms||
           r.mono_ms-r.sample_ms>energy_max_gap_ms||!temperature_ok(r.temperature_c[0])||!temperature_ok(r.temperature_c[1])){
            if(r.mono_ms>=start_){bad_=true;}
            else seen_=false;
            return;
        }
        if(seen_&&r.sample_ms==prev_.ms)return;
        Point p{r.sample_ms,archive_seq,double(r.temperature_c[0]),double(r.temperature_c[1])};
        if(p.ms<=start_){
            prev_=p;seen_=true;return;
        }
        if(!seen_||p.ms<=prev_.ms||p.ms-prev_.ms>energy_max_gap_ms){bad_=true;return;}
        if(!upstream_checked_){
            upstream_checked_=true;
            source_possible_=prev_.ms<=start_&&std::isfinite(threshold_)&&prev_.outlet<threshold_;
        }
        if(source_possible_&&!source_.valid&&p.ms<=stop_&&prev_.outlet<threshold_&&p.outlet>=threshold_){
            source_={true,std::max(start_,prev_.ms),p.ms,prev_.seq,p.seq};
        }
        const auto a=std::max(prev_.ms,start_),b=std::min(p.ms,stop_);
        if(b>a){
            const auto frac=[&](uint64_t t){return double(t-prev_.ms)/double(p.ms-prev_.ms);};
            const double oa=prev_.outlet+(p.outlet-prev_.outlet)*frac(a),ob=prev_.outlet+(p.outlet-prev_.outlet)*frac(b);
            const double ia=prev_.inlet+(p.inlet-prev_.inlet)*frac(a),ib=prev_.inlet+(p.inlet-prev_.inlet)*frac(b);
            const double da=oa-ia,db=ob-ib;
            // Pipe proxy with reversed temperature differential is not a valid hot draw measurement.
            if(da<0||db<0){bad_=true;return;}
            if(!covered_)first_=prev_.seq;
            last_=p.seq;const auto dt=b-a;covered_+=dt;
            integral_out_+=(oa+ob)*0.5*double(dt);integral_in_+=(ia+ib)*0.5*double(dt);
            min_delta_=std::min(min_delta_,std::min(da,db));max_delta_=std::max(max_delta_,std::max(da,db));
        }
        prev_=p;
        if(p.ms>=stop_)done_=true;
    }
    SourceBracket source()const{return bad_?SourceBracket{}:source_;}
    DrawHeat heat(double min_l,double estimate_l,double max_l)const{
        DrawHeat r;
        if(bad_||!done_||start_>=stop_||covered_!=stop_-start_||!std::isfinite(min_l)||!std::isfinite(estimate_l)||!std::isfinite(max_l)||
           min_l<=0||estimate_l<min_l||max_l<estimate_l||max_l>100)return r;
        r.mean_outlet_c=integral_out_/double(covered_);r.mean_inlet_c=integral_in_/double(covered_);
        r.mean_delta_c=r.mean_outlet_c-r.mean_inlet_c;
        r.min_sample_delta_c=min_delta_;r.max_sample_delta_c=max_delta_;
        r.kwh=estimate_l*r.mean_delta_c*water_kwh_per_l_kelvin;
        r.min_proxy_kwh=min_l*min_delta_*water_kwh_per_l_kelvin;
        r.max_proxy_kwh=max_l*max_delta_*water_kwh_per_l_kelvin;
        r.first_seq=first_;r.last_seq=last_;r.valid=true;return r;
    }
private:
    struct Point {uint64_t ms=0,seq=0;double outlet=0,inlet=0;};
    uint64_t start_,stop_,covered_=0,first_=0,last_=0;uint32_t revision_;double threshold_;
    bool seen_=false,done_=false,bad_=false,upstream_checked_=false,source_possible_=false;
    Point prev_{};SourceBracket source_{};
    double integral_out_=0,integral_in_=0,min_delta_=INFINITY,max_delta_=-INFINITY;
};
struct ComparisonPair {
    bool valid=false;uint64_t before_seq=0,after_seq=0,before_ms=0,after_ms=0;
    ArchiveRecord before{},after{};
};
inline bool comparison_snapshot(const ArchiveRecord& r){
    constexpr uint16_t required=sensor_valid|estimate_valid|flow_known;
    constexpr uint16_t forbidden=flow_active|held|settling_timeout;
    if((r.flags&required)!=required||(r.flags&forbidden)||r.phase!=0||r.sample_ms>r.mono_ms||r.mono_ms-r.sample_ms>3000||
       !std::isfinite(r.reference_35c_l)||!std::isfinite(r.capacity_l)||r.capacity_l<=0)return false;
    for(unsigned i=0;i<5;++i)if(!std::isfinite(r.comparison_raw_l[i])||!std::isfinite(r.comparison_gated_l[i]))return false;
    return true;
}
class DrawComparison {
public:
    DrawComparison(uint64_t start,uint64_t stop,uint32_t revision):start_(start),stop_(stop),revision_(revision){}
    void add(uint64_t seq,const ArchiveRecord& r){
        if(done_||r.sensor_revision!=revision_||!seq)return;
        if(r.mono_ms<=start_){
            if(start_-r.mono_ms<=3000&&comparison_snapshot(r)){result_.before=r;result_.before_seq=seq;result_.before_ms=r.sample_ms;}
            return;
        }
        if(r.mono_ms<stop_)return;
        if(r.mono_ms-stop_>operational_gate_config().timeout_ms){done_=true;return;}
        if(!result_.before_seq)return;
        const auto flow=r.flow_sequence,baseline=result_.before.flow_sequence;
        if(flow<baseline||flow-baseline>2||!(r.flags&flow_known)){done_=true;return;}
        if(flow-baseline!=2||!comparison_snapshot(r)||r.sample_ms<stop_)return;
        if(r.capacity_l!=result_.before.capacity_l){done_=true;return;}
        result_.after=r;result_.after_seq=seq;result_.after_ms=r.sample_ms;result_.valid=true;done_=true;
    }
    ComparisonPair result()const{return result_;}
private:
    uint64_t start_,stop_;uint32_t revision_;bool done_=false;ComparisonPair result_{};
};
}
