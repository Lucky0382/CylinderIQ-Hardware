#pragma once
#include "outlet_calibration.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace ciq {
// All timestamps are original leaf read-completion times, not water temperature times.
struct ThermalPoint {uint64_t seq=0,ms=0;double c=0;bool valid=false;};
enum class ThermalQuality:uint8_t {unavailable,insufficient,gap,already_crossed,no_crossing,reheated,poor_fit,valid};
inline const char* thermal_quality(ThermalQuality q){
    switch(q){case ThermalQuality::insufficient:return "insufficient";case ThermalQuality::gap:return "gap";
    case ThermalQuality::already_crossed:return "already_crossed";case ThermalQuality::no_crossing:return "no_crossing";
    case ThermalQuality::reheated:return "reheated";case ThermalQuality::poor_fit:return "poor_fit";case ThermalQuality::valid:return "valid";
    default:return "unavailable";}
}
struct ArrivalResult {
    ThermalQuality quality=ThermalQuality::unavailable;
    uint64_t lower_ms=0,upper_ms=0,estimate_ms=0,first_seq=0,last_seq=0;
    double initial_c=NAN;uint64_t initial_ms=0;
};
struct CoolingResult {
    ThermalQuality quality=ThermalQuality::unavailable;
    unsigned count=0;uint64_t first_ms=0,last_ms=0,first_seq=0,last_seq=0;
    double tau_s=NAN,r2=NAN,ambient_c=NAN,start_c=NAN,end_c=NAN;
};
constexpr uint64_t thermal_baseline_max_ms=35000,thermal_arrival_gap_ms=5000;
constexpr uint64_t thermal_cooling_gap_ms=12000,thermal_cooling_window_ms=120000;
class OutletThermal {
public:
    OutletThermal(uint64_t start,uint64_t stop,OutletPath path,double threshold,double ambient)
        :start_(start),stop_(stop),direction_(path==OutletPath::hot?1.0:-1.0),threshold_(threshold),ambient_(ambient){}
    void add(const ThermalPoint& p){
        if(!p.seq)return;
        if(seen_&&(p.seq<=prev_.seq||p.ms<=prev_.ms)){order_error_=true;return;}
        const bool consecutive=seen_&&p.seq-prev_.seq==1;
        const bool good=p.valid&&std::isfinite(p.c)&&p.c>=-55&&p.c<=125;
        if(p.ms<=start_&&start_-p.ms<=thermal_baseline_max_ms){
            baseline_=p;baseline_.valid=good;
        }
        if(p.ms>start_&&p.ms<=stop_&&!arrival_done_){
            if(!baseline_.valid){arrival_.quality=ThermalQuality::insufficient;arrival_done_=true;}
            else if(direction_*(baseline_.c-threshold_)>=0){arrival_.quality=ThermalQuality::already_crossed;arrival_done_=true;}
            else if(!good||!seen_||!prev_.valid||!consecutive||p.ms-prev_.ms>thermal_arrival_gap_ms){
                arrival_.quality=ThermalQuality::gap;arrival_done_=true;
            }else if(direction_*(prev_.c-threshold_)<0&&direction_*(p.c-threshold_)>=0){
                arrival_.lower_ms=std::max(start_,prev_.ms);arrival_.upper_ms=p.ms;
                // Midpoint is a candidate only. Bounds are the observed bracket.
                arrival_.estimate_ms=arrival_.lower_ms+(p.ms-arrival_.lower_ms)/2;
                arrival_.first_seq=prev_.seq;arrival_.last_seq=p.seq;
                arrival_.quality=ThermalQuality::valid;arrival_done_=true;
            }
        }
        if(p.ms>stop_&&p.ms-stop_<=thermal_cooling_window_ms&&!cooling_done_)cool(p,good,consecutive);
        prev_=p;prev_.valid=good;seen_=true;
    }
    ArrivalResult arrival()const{
        auto a=arrival_;
        if(order_error_){a.quality=ThermalQuality::gap;return a;}
        if(baseline_.valid){a.initial_c=baseline_.c;a.initial_ms=baseline_.ms;}
        if(!arrival_done_)a.quality=baseline_.valid?ThermalQuality::no_crossing:ThermalQuality::insufficient;
        return a;
    }
    CoolingResult cooling()const{
        auto c=cooling_;c.ambient_c=ambient_;
        if(order_error_){c.quality=ThermalQuality::gap;return c;}
        if(cooling_done_&&c.quality!=ThermalQuality::unavailable)return c;
        if(c.count<4||c.last_ms-c.first_ms<20000){c.quality=ThermalQuality::insufficient;return c;}
        const double n=c.count,xx=n*sxx_-sx_*sx_,yy=n*syy_-sy_*sy_,xy=n*sxy_-sx_*sy_;
        if(xx<=0||yy<=0||xy>=0){c.quality=ThermalQuality::poor_fit;return c;}
        c.tau_s=-xx/xy;c.r2=std::min(1.0,xy*xy/(xx*yy));
        if(!std::isfinite(c.tau_s)||c.tau_s<1||c.tau_s>3600||c.r2<0.9||
           direction_*(c.start_c-c.end_c)<1.0){c.quality=ThermalQuality::poor_fit;return c;}
        c.quality=ThermalQuality::valid;return c;
    }
private:
    void cool(const ThermalPoint& p,bool good,bool consecutive){
        auto& c=cooling_;
        if(!std::isfinite(ambient_)||ambient_<-55||ambient_>125){c.quality=ThermalQuality::insufficient;cooling_done_=true;return;}
        if(!good||!seen_||!prev_.valid||!consecutive||p.ms-prev_.ms>thermal_cooling_gap_ms||
           (!c.count&&p.ms-stop_>thermal_cooling_gap_ms)){
            c.quality=ThermalQuality::gap;cooling_done_=true;return;
        }
        const double delta=direction_*(p.c-ambient_);
        // A cold pipe warms towards ambient; the signed contrast decays in both paths.
        if(delta<2.0){cooling_done_=true;return;}
        if(c.count&&direction_*(p.c-prev_.c)>0.5){c.quality=ThermalQuality::reheated;cooling_done_=true;return;}
        if(!c.count){c.first_ms=p.ms;c.first_seq=p.seq;c.start_c=p.c;}
        c.last_ms=p.ms;c.last_seq=p.seq;c.end_c=p.c;++c.count;
        const double x=double(p.ms-c.first_ms)/1000.0,y=std::log(delta);
        sx_+=x;sy_+=y;sxx_+=x*x;syy_+=y*y;sxy_+=x*y;
    }
    uint64_t start_,stop_;double direction_,threshold_,ambient_;
    bool seen_=false,arrival_done_=false,cooling_done_=false,order_error_=false;
    ThermalPoint prev_{},baseline_{};ArrivalResult arrival_{};CoolingResult cooling_{};
    double sx_=0,sy_=0,sxx_=0,syy_=0,sxy_=0;
};
}
