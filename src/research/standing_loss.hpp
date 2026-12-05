#pragma once
#include "draw_energy.hpp"
namespace ciq {
constexpr uint64_t standing_min_ms=900000,standing_max_gap_ms=3000;
enum class StandingQuality:uint8_t {insufficient,gap,flow,configuration,unstable,observed};
inline const char* standing_quality(StandingQuality q){
    switch(q){case StandingQuality::gap:return "gap";case StandingQuality::flow:return "flow";
    case StandingQuality::configuration:return "configuration";case StandingQuality::unstable:return "unstable";
    case StandingQuality::observed:return "observed";default:return "insufficient";}
}
struct StandingResult {
    StandingQuality quality=StandingQuality::insufficient;
    uint64_t first_seq=0,last_seq=0,first_ms=0,last_ms=0;
    ArchiveRecord first{},last{};
    unsigned samples=0;
};
// Outer clock interval is used for the no-flow evidence; inner interval for
// the endpoint snapshots. No estimate of bulk water temperature is made.
class StandingObservation {
public:
    StandingObservation(uint64_t outer_start,uint64_t inner_start,uint64_t inner_stop,uint64_t outer_stop)
        :outer_start_(outer_start),inner_start_(inner_start),inner_stop_(inner_stop),outer_stop_(outer_stop){}
    void add(uint64_t seq,const ArchiveRecord& r){
        if(done_||!seq)return;
        if(r.mono_ms<=outer_start_&&!begun_){previous_=r;previous_seq_=seq;have_=true;return;}
        if(!begun_){
            begun_=true;
            if(!have_||outer_start_-previous_.mono_ms>standing_max_gap_ms){fail(StandingQuality::insufficient);return;}
            if(!check(previous_)){return;}
        }
        if(seq!=previous_seq_+1||r.mono_ms<previous_.mono_ms||r.mono_ms-previous_.mono_ms>standing_max_gap_ms){fail(StandingQuality::gap);return;}
        if(r.sensor_revision!=previous_.sensor_revision||r.capacity_l!=previous_.capacity_l||r.target_c!=previous_.target_c){fail(StandingQuality::configuration);return;}
        if(r.flow_sequence!=previous_.flow_sequence||!check(r)){if(!done_)fail(StandingQuality::flow);return;}
        if(r.sample_ms<previous_.sample_ms||r.sample_ms-previous_.sample_ms>standing_max_gap_ms){fail(StandingQuality::gap);return;}
        if(r.sample_ms>=inner_start_&&r.sample_ms<=inner_stop_&&r.mono_ms<=inner_stop_&&(!result_.samples||r.sample_ms>result_.last_ms)){
            if(!result_.samples){result_.first=r;result_.first_ms=r.sample_ms;result_.first_seq=seq;}
            result_.last=r;result_.last_ms=r.sample_ms;result_.last_seq=seq;++result_.samples;
        }
        previous_=r;previous_seq_=seq;
        if(r.mono_ms>=outer_stop_){
            done_=true;
            if(result_.samples>=2&&result_.last_ms-result_.first_ms>=standing_min_ms&&
               result_.first_ms-inner_start_<=standing_max_gap_ms&&inner_stop_-result_.last_ms<=standing_max_gap_ms)
                result_.quality=StandingQuality::observed;
        }
    }
    StandingResult result()const{return result_;}
private:
    bool check(const ArchiveRecord& r){
        if(!(r.flags&flow_known)||(r.flags&flow_active)){fail(StandingQuality::flow);return false;}
        if(!comparison_snapshot(r)||!temperature_ok(r.temperature_c[0])||!temperature_ok(r.temperature_c[1])||!temperature_ok(r.temperature_c[2])){
            fail(StandingQuality::unstable);return false;}
        return true;
    }
    void fail(StandingQuality q){result_.quality=q;done_=true;}
    uint64_t outer_start_,inner_start_,inner_stop_,outer_stop_,previous_seq_=0;
    bool begun_=false,have_=false,done_=false;
    ArchiveRecord previous_{};StandingResult result_{};
};
// Manufacturer reference arithmetic, not a fitted loss rate or actual
// installed fixture heat transfer coefficient. Only a constant-loss scenario.
inline double declared_loss_scenario_kwh(double daily_kwh,uint64_t duration_ms){
    return std::isfinite(daily_kwh)&&daily_kwh>=0?daily_kwh*double(duration_ms)/86400000.0:NAN;
}
inline double uniform_water_delta_c(double loss_kwh,double litres){
    return std::isfinite(loss_kwh)&&loss_kwh>=0&&std::isfinite(litres)&&litres>0?
        loss_kwh/(litres*water_kwh_per_l_kelvin):NAN;
}
}
