#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
#include <cstdint>

namespace ciq {
struct Estimate { bool valid; double litres; };
inline Estimate invalid_estimate() { return {false, NAN}; }
inline bool temperature_ok(double t) { return std::isfinite(t) && t >= -55 && t <= 125; }

// Unrounded operational candidate; target and cylinder capacity are explicit.
// Missing/stale inputs are invalid, not HA's float(0) fallback.
inline Estimate thermal_estimate(double outlet, double inlet, bool fresh, double target_c, double capacity_l) {
    if (!fresh || !temperature_ok(outlet) || !temperature_ok(inlet)) return invalid_estimate();
    if (!std::isfinite(target_c) || target_c < 35 || target_c > 65 || !std::isfinite(capacity_l) || capacity_l <= 0) return invalid_estimate();
    if (outlet <= target_c || outlet <= inlet) return {true, 0};
    return {true, std::min(capacity_l, capacity_l * ((outlet - target_c) / (outlet - inlet)))};
}
// Exact valid-input HA reference, rounded to even at half litres.
inline Estimate ha_reference(double outlet, double inlet, bool fresh) {
    const Estimate e = thermal_estimate(outlet, inlet, fresh, 35.0, 120.0);
    if (!e.valid) return e;
    const double x = e.litres;
    const double whole = std::floor(x), fraction = x - whole;
    return {true, whole + (fraction > 0.5 || (fraction == 0.5 && std::fmod(whole, 2.0) != 0) ? 1.0 : 0.0)};
}

struct ThermalSample {
    uint64_t ms; // common monotonic sample time; caller validates individual sensor ages
    double outlet, inlet, mains;
    bool fresh;
};
struct GateConfig {
    uint64_t min_hold_ms = 20000;
    uint64_t stable_ms = 15000;
    uint64_t timeout_ms = 240000;
    uint64_t max_sample_gap_ms = 3000;
    double band_c = 0.35;
    double target_c = 42.0;
    double capacity_l = 120.0;
};
// V11R operational recovery guard. The legacy threshold bank keeps its
// original timing for research comparability. These are provisional limits
// informed by the observed ~30-minute pipe transient, not calibrated accuracy.
inline GateConfig operational_gate_config(GateConfig c = {}) {
    c.min_hold_ms = 30 * 60 * 1000;
    c.stable_ms = 2 * 60 * 1000;
    c.timeout_ms = 45 * 60 * 1000;
    return c;
}
enum class Phase { idle, flowing, settling, flow_unknown };
struct GateOutput {
    Phase phase;
    Estimate raw, displayed;
    bool held, timed_out;
};

// Call with debounced mains activity and an atomic temperature snapshot.
// No volume is attributed to a draw and no heater commands originate here.
class FlowGate {
public:
    explicit FlowGate(GateConfig c = {}) : c_(c) {}
    GateOutput update(uint64_t now, bool flow_known, bool flow, const ThermalSample& s) {
        const bool usable = s.fresh && s.ms <= now && now - s.ms <= c_.max_sample_gap_ms;
        const Estimate raw = thermal_estimate(s.outlet, s.inlet, usable, c_.target_c, c_.capacity_l);
        const bool all_valid = raw.valid && temperature_ok(s.mains);
        const bool config_ok = c_.stable_ms > 0 && c_.max_sample_gap_ms > 0 &&
            c_.timeout_ms >= std::max(c_.min_hold_ms, c_.stable_ms) &&
            std::isfinite(c_.band_c) && c_.band_c > 0;
        if (!config_ok || (initialized_ && now < last_now_)) {
            *this = FlowGate(c_);
            return {Phase::flow_unknown, raw, invalid_estimate(), false, false};
        }
        initialized_ = true;
        last_now_ = now;
        if (!flow_known) {
            phase_ = Phase::flow_unknown; stable_ = false;
            return {phase_, raw, invalid_estimate(), false, false};
        }
        if (flow) {
            phase_ = Phase::flowing; stable_ = false;
        } else if (phase_ == Phase::flowing || phase_ == Phase::flow_unknown) {
            phase_ = Phase::settling; stopped_ = now; stable_ = false;
        }
        if (phase_ == Phase::idle) {
            last_ = all_valid ? raw : invalid_estimate();
            return {phase_, raw, last_, false, false};
        }
        if (phase_ == Phase::settling) {
            if (!all_valid || s.ms < stopped_) stable_ = false;
            else if (!stable_ || s.ms < previous_ms_ || s.ms - previous_ms_ > c_.max_sample_gap_ms ||
                     std::fabs(s.outlet - anchor_.outlet) > c_.band_c ||
                     std::fabs(s.inlet - anchor_.inlet) > c_.band_c ||
                     std::fabs(s.mains - anchor_.mains) > c_.band_c) {
                anchor_ = s; stable_ = true;
            }
            if (all_valid && stable_) {
                previous_ms_ = s.ms;
                if (now - stopped_ >= c_.min_hold_ms && s.ms - anchor_.ms >= c_.stable_ms) {
                    phase_ = Phase::idle; last_ = raw;
                    return {phase_, raw, last_, false, false};
                }
            }
        }
        const bool timeout = phase_ == Phase::settling && now - stopped_ >= c_.timeout_ms;
        // Held display is historical only; downstream must never use it as fresh control data.
        return {phase_, raw, all_valid && !timeout ? last_ : invalid_estimate(), true, timeout};
    }
private:
    GateConfig c_;
    Phase phase_ = Phase::idle;
    Estimate last_ = invalid_estimate();
    bool initialized_ = false, stable_ = false;
    uint64_t stopped_ = 0, last_now_ = 0, previous_ms_ = 0;
    ThermalSample anchor_{};
};

// Fixed comparison thresholds share the same flow and sample history.
constexpr size_t comparison_count = 5;
constexpr double comparison_targets[comparison_count] = {35, 40, 42, 45, 50};
inline GateConfig with_target(GateConfig c, double target) {
    c.target_c = target;
    return c;
}
class ThresholdBank {
public:
    explicit ThresholdBank(GateConfig c = {}) : gates_{{
        FlowGate(with_target(c,35)), FlowGate(with_target(c,40)),
        FlowGate(with_target(c,42)), FlowGate(with_target(c,45)),
        FlowGate(with_target(c,50))
    }} {}
    std::array<GateOutput,comparison_count> update(uint64_t now, bool flow_known,
                                                   bool flow, const ThermalSample& sample) {
        std::array<GateOutput,comparison_count> out{};
        for(size_t i=0;i<comparison_count;++i)
            out[i]=gates_[i].update(now,flow_known,flow,sample);
        return out;
    }
private:
    std::array<FlowGate,comparison_count> gates_;
};

// Measured volume to a specified thermal threshold is an effective volume,
// not geometric pipe capacity. Caller must retain temperatures, threshold,
// timestamps and calibration context and reject variable/mixed-flow trials.
struct FlowEstimate { bool valid; double lpm; };
inline FlowEstimate average_flow_lpm(double measured_l, uint64_t duration_ms) {
    if (!std::isfinite(measured_l) || measured_l <= 0 || !duration_ms) return {false, NAN};
    const double q = measured_l * 60000.0 / static_cast<double>(duration_ms);
    return std::isfinite(q) ? FlowEstimate{true, q} : FlowEstimate{false, NAN};
}
} // namespace ciq
