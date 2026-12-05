#pragma once
#include "../../src_c6/research/meter_archive_wire.hpp"
#include <algorithm>
#include <cmath>
namespace ciq {
constexpr uint64_t meter_power_gap_ms=20000,meter_counter_gap_ms=120000;
constexpr double meter_idle_w=20,meter_heating_w=100;
struct MeterIntervalResult {
    bool power_valid=false,counter_valid=false,idle_observed=false;
    bool regression=false,discontinuity=false;
    double power_kwh=NAN,counter_lo_kwh=NAN,counter_hi_kwh=NAN;
    double max_observed_w=NAN;
    uint64_t first_power_seq=0,last_power_seq=0,first_counter_seq=0,last_counter_seq=0;
    unsigned heating_starts=0,heating_stops=0;
    uint64_t heating_observed_ms=0,ambiguous_ms=0;
};
class MeterInterval {
public:
    MeterInterval(uint64_t start,uint64_t stop,const Ieee& id,uint8_t role,uint32_t revision)
        :start_(start),stop_(stop),id_(id),role_(role),revision_(revision){}
    void add(const MeterRecord& r){
        if(r.ieee!=id_)return;
        if(r.role!=role_||r.role_revision!=revision_){mapping_bad_=true;return;}
        if(r.cluster==zcl_electrical&&r.attribute>=0x0604&&r.attribute<=0x0605&&power_seen_&&!power_done_&&
           (r.scale.multiplier!=power_scale_.multiplier||r.scale.divisor!=power_scale_.divisor))power_bad_=true;
        if(r.cluster==zcl_meter&&counter_seen_&&!after_known_&&
           (r.scale.multiplier!=counter_scale_.multiplier||r.scale.divisor!=counter_scale_.divisor||
            !(r.flags&meter_unit_known)||!(r.flags&meter_unit_kwh)))counter_bad_=true;
        if(r.cluster==zcl_electrical&&r.attribute==0x050b)power_point(r);
        if(r.cluster==zcl_meter&&r.attribute==0)counter_point(r);
    }
    MeterIntervalResult result(bool stream_ok)const{
        auto out=result_;
        out.discontinuity=!stream_ok||mapping_bad_||power_bad_||counter_bad_;
        if(!stream_ok||mapping_bad_||stop_<=start_)return out;
        if(!power_bad_&&covered_==stop_-start_&&power_seen_){
            out.power_valid=true;out.power_kwh=integral_/3600000000.0;
            out.idle_observed=idle_;out.max_observed_w=max_w_;
        }
        if(!counter_bad_&&before_known_&&after_known_&&after_.rx_ms>=stop_&&before_.rx_ms<=start_&&
           start_-before_.rx_ms<=meter_counter_gap_ms&&after_.rx_ms-stop_<=meter_counter_gap_ms){
            const auto d=meter_counter_delta(before_,after_,true);
            if(d.quality==CounterQuality::candidate){
                out.counter_valid=true;out.counter_hi_kwh=d.kwh;out.counter_lo_kwh=0;
                out.first_counter_seq=before_.seq;out.last_counter_seq=after_.seq;
                if(inner_first_known_&&inner_last_known_&&inner_last_.seq>inner_first_.seq){
                    const auto inner=meter_counter_delta(inner_first_,inner_last_,true);
                    if(inner.quality==CounterQuality::candidate)out.counter_lo_kwh=inner.kwh;
                    else out.counter_valid=false;
                }
            }
        }
        return out;
    }
private:
    void power_point(const MeterRecord& r){
        if(r.rx_ms<start_&&start_-r.rx_ms>meter_power_gap_ms)return;
        if(r.rx_ms>stop_&&r.rx_ms-stop_>meter_power_gap_ms)return;
        if(power_done_)return;
        const auto raw=uint16_t(read_le(r.raw.data(),2));
        const auto signed_raw=int16_t(raw<=0x7fff?int32_t(raw):int32_t(raw)-65536);
        const double w=(r.flags&meter_accepted)?power(signed_raw,r.scale):NAN;
        if(!std::isfinite(w)||w<0||w>10000){power_bad_=true;return;}
        if(power_seen_&&(r.scale.multiplier!=power_scale_.multiplier||r.scale.divisor!=power_scale_.divisor||
           r.rx_ms<prev_ms_||(r.rx_ms==prev_ms_&&w!=prev_w_))){power_bad_=true;return;}
        if(power_seen_&&r.rx_ms==prev_ms_)return;
        if(power_seen_&&r.rx_ms>start_&&prev_ms_<stop_){
            if(r.rx_ms-prev_ms_>meter_power_gap_ms){power_bad_=true;return;}
            const uint64_t a=std::max(start_,prev_ms_),b=std::min(stop_,r.rx_ms);
            if(b>a){
                const auto value=[&](uint64_t t){return prev_w_+(w-prev_w_)*double(t-prev_ms_)/double(r.rx_ms-prev_ms_);};
                const double wa=value(a),wb=value(b);
                const auto dt=b-a;integral_+=(wa+wb)*0.5*double(dt);covered_+=dt;
                max_w_=std::max(max_w_,std::max(wa,wb));idle_ &= prev_w_<=meter_idle_w&&w<=meter_idle_w;
                if(prev_w_>=meter_heating_w&&w>=meter_heating_w)result_.heating_observed_ms+=dt;
                else if(prev_w_>meter_idle_w||w>meter_idle_w)result_.ambiguous_ms+=dt;
                if(prev_ms_>=start_&&r.rx_ms<=stop_){
                    if(prev_w_<=meter_idle_w&&w>=meter_heating_w)++result_.heating_starts;
                    if(prev_w_>=meter_heating_w&&w<=meter_idle_w)++result_.heating_stops;
                }
                if(!result_.first_power_seq)result_.first_power_seq=prev_seq_;
                result_.last_power_seq=r.seq;
            }
        }
        power_seen_=true;power_scale_=r.scale;prev_ms_=r.rx_ms;prev_w_=w;prev_seq_=r.seq;
        if(r.rx_ms>=stop_)power_done_=true;
    }
    void counter_point(const MeterRecord& r){
        if(r.rx_ms<start_&&start_-r.rx_ms>meter_counter_gap_ms)return;
        if(r.rx_ms>stop_&&r.rx_ms-stop_>meter_counter_gap_ms)return;
        if(after_known_)return;
        if(!counter_known(r)){counter_bad_=true;return;}
        if(counter_seen_){
            const auto d=meter_counter_delta(previous_,r,true);
            if(r.rx_ms==previous_.rx_ms&&read_le(r.raw.data(),6)==read_le(previous_.raw.data(),6)&&
               r.scale.multiplier==previous_.scale.multiplier&&r.scale.divisor==previous_.scale.divisor)return;
            if(d.quality!=CounterQuality::candidate){
                counter_bad_=true;result_.regression=d.quality==CounterQuality::regression;return;
            }
            if(r.rx_ms-previous_.rx_ms>meter_counter_gap_ms){counter_bad_=true;return;}
        }
        previous_=r;counter_seen_=true;counter_scale_=r.scale;
        if(r.rx_ms<=start_){before_=r;before_known_=true;}
        if(r.rx_ms>=start_&&r.rx_ms<=stop_){
            if(!inner_first_known_){inner_first_=r;inner_first_known_=true;}
            inner_last_=r;inner_last_known_=true;
        }
        if(r.rx_ms>=stop_){after_=r;after_known_=true;}
    }
    uint64_t start_,stop_;Ieee id_;uint8_t role_;uint32_t revision_;
    bool mapping_bad_=false,power_bad_=false,counter_bad_=false,power_seen_=false,power_done_=false,counter_seen_=false,idle_=true;
    bool before_known_=false,after_known_=false,inner_first_known_=false,inner_last_known_=false;
    Scale power_scale_{},counter_scale_{};
    uint64_t prev_ms_=0,prev_seq_=0,covered_=0;double prev_w_=0,integral_=0,max_w_=0;
    MeterRecord before_{},after_{},inner_first_{},inner_last_{},previous_{};
    MeterIntervalResult result_{};
};
}
