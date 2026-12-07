#pragma once
#include <cstdint>

namespace ciq {
struct FlowInputState {
    bool known=false, active=false, changed=false;
    uint64_t edge_ms=0, sequence=0;
    bool raw_high=false;
    uint64_t raw_samples=0,raw_edges=0;
};
// Single owner. Pass the raw GPIO level (LOW = flow).
// An initial debounced state is not an observed physical edge.
class FlowInput {
public:
    explicit FlowInput(uint32_t debounce_ms=50): debounce_ms_(debounce_ms?debounce_ms:50) {}
    FlowInputState update(bool gpio_high,uint64_t now) {
        const bool raw_active=!gpio_high;
        state_.changed=false;
        if(initialized_ && now<last_ms_) {
            *this=FlowInput(debounce_ms_);
            return state_;
        }
        if(state_.raw_samples&&state_.raw_high!=gpio_high)++state_.raw_edges;
        state_.raw_high=gpio_high;++state_.raw_samples;
        last_ms_=now;
        if(!initialized_ || raw_active!=candidate_) {
            initialized_=true;candidate_=raw_active;candidate_since_=now;
        }
        if(now-candidate_since_>=debounce_ms_) {
            if(!state_.known) {
                state_.known=true;state_.active=candidate_;
                state_.edge_ms=candidate_since_;
            } else if(state_.active!=candidate_) {
                state_.active=candidate_;state_.changed=true;
                state_.edge_ms=candidate_since_;++state_.sequence;
            }
        }
        return state_;
    }
private:
    uint32_t debounce_ms_;
    bool initialized_=false,candidate_=false;
    uint64_t candidate_since_=0,last_ms_=0;
    FlowInputState state_{};
};
}
