#pragma once
#include <cstdint>
namespace ciq {
constexpr int leak_wet_threshold=3200;
constexpr int leak_dry_threshold=3400;
constexpr uint64_t leak_clear_ms=2000;
struct LeakInputState {
    bool known=false,wet=false;
    int adc=-1;
    uint64_t count=0,last_wet_ms=0;
};
// Single owner. ADC failure is unknown, never a dry reading. Hold detection
// through transient errors and require continuous dry evidence before clearing.
class LeakInput {
public:
    LeakInputState update(bool ok,int adc,uint64_t now){
        if(seen_&&now<last_ms_){*this=LeakInput{};}
        if(seen_&&now-last_ms_>300)dry_pending_=false;
        seen_=true;last_ms_=now;
        if(!ok||adc<0||adc>4095){
            state_.known=false;state_.adc=-1;dry_pending_=false;return state_;
        }
        state_.adc=adc;
        if(adc<leak_wet_threshold){
            if(!state_.wet){++state_.count;state_.last_wet_ms=now;}
            state_.known=true;state_.wet=true;dry_pending_=false;
        }else if(adc>=leak_dry_threshold){
            if(!dry_pending_){dry_pending_=true;dry_since_=now;}
            if(now-dry_since_>=leak_clear_ms){
                state_.known=true;state_.wet=false;
            }else if(!state_.wet){state_.known=false;}
        }else{
            dry_pending_=false;
            // A midband reading cannot establish dry on startup or after failure.
            if(!state_.wet)state_.known=false;
        }
        return state_;
    }
private:
    LeakInputState state_{};
    bool seen_=false,dry_pending_=false;
    uint64_t last_ms_=0,dry_since_=0;
};
}
