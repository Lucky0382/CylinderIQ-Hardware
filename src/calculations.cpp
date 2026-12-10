// Research Edition: pure monitoring and estimation; no relay or valve commands.
#include "calculations.h"
#include "research/research_thermal.hpp"
#include "research/flow_gpio.hpp"
#include "research/leak_gpio.hpp"
#include "research/archive_runtime.hpp"
#include "nvs_store.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <cmath>

static const char* TAG="research_calc";
static SemaphoreHandle_t s_mutex=nullptr;
static calc_result_t s_result{};
static ciq::GateConfig s_config; // agreed default 120 L, 42 C
static ciq::FlowGate s_gate(ciq::operational_gate_config(s_config));
static ciq::ThresholdBank s_comparison(s_config);
static_assert(CIQ_COMPARISON_COUNT == ciq::comparison_count, "comparison schema mismatch");
static uint32_t s_revision=0;
static bool s_revision_known=false;
static float s_previous_tundish=NAN;
static uint64_t s_tundish_ms=0;
static float s_shower=NAN,s_bath=NAN;

static float value(ciq::Estimate e){return e.valid?static_cast<float>(e.litres):NAN;}
static calc_result_t empty_result(){
    calc_result_t r{};
    r.hot_outlet=r.cylinder_inlet=r.mains_supply=r.tundish=NAN;
    r.flow_rate_lpm=r.snapshot_usable=r.actual_usable_litres=NAN;
    r.ha_reference_litres=r.usable_litres=r.hot_pct=NAN;
    r.showers_remaining=r.baths_remaining=r.recovery_min=r.cost_pence=NAN;
    r.tundish_surge_delta=NAN;r.phase=3;r.leak_adc=-1;
    r.target_c=s_config.target_c;r.capacity_l=s_config.capacity_l;
    for(size_t i=0;i<ciq::comparison_count;++i) {
        r.comparison_target_c[i]=ciq::comparison_targets[i];
        r.comparison_raw_l[i]=r.comparison_gated_l[i]=NAN;
    }
    return r;
}
void calc_init(void) {
    s_mutex=xSemaphoreCreateMutex();configASSERT(s_mutex);
    s_result=empty_result();
    int profile=nvs_get_active_profile();
    if(profile>=0&&profile<=2){s_shower=nvs_get_preset(profile,"shower");s_bath=nvs_get_preset(profile,"bath");}
    // Both inputs are initialized in the calculation owner after other peripherals.
}
void calc_run(void) {
    if(!s_mutex)return;
    static bool flow_initialized=false;
    if(!flow_initialized){
        flow_initialized=true;
        const auto err=ciq::flow_gpio_init();
        if(err!=ESP_OK)ESP_LOGE(TAG,"GPIO13 initialization failed: %s",esp_err_to_name(err));
        // IDF 5.2.1 RTC-to-digital mux selection clears the shared RTC
        // iomux clock enable. Initialize the analogue pad after digital pins.
        const auto leak_err=ciq::leak_gpio_init();
        if(leak_err!=ESP_OK)ESP_LOGE(TAG,"GPIO6 leak ADC initialization failed: %s",esp_err_to_name(leak_err));
    }
    const auto flow=ciq::flow_gpio_poll();
    const auto s=sensors_get();
    const auto now=static_cast<uint64_t>(esp_timer_get_time()/1000);
    if(!s_revision_known||s_revision!=s.config_revision) {
        s_gate=ciq::FlowGate(ciq::operational_gate_config(s_config));s_comparison=ciq::ThresholdBank(s_config);s_revision=s.config_revision;s_revision_known=true;
        s_previous_tundish=NAN;s_tundish_ms=0;
    }
    const ciq::ThermalSample input{s.sample_ms,s.hot_outlet,s.cylinder_inlet,s.mains_supply,s.valid};
    const auto g=s_gate.update(now,flow.known,flow.active,input);
    const auto comparisons=s_comparison.update(now,flow.known,flow.active,input);
    const auto reference=ciq::ha_reference(s.hot_outlet,s.cylinder_inlet,s.valid);
    // Tundish thermal observation only, no inferred PRV actuation or commands.
    float surge=NAN;
    if(!std::isfinite(s.tundish)) {s_previous_tundish=NAN;s_tundish_ms=0;}
    else if(s.tundish_sample_ms!=s_tundish_ms) {
        if(std::isfinite(s_previous_tundish)&&s.tundish_sample_ms>s_tundish_ms&&
           s.tundish_sample_ms-s_tundish_ms<=3000)
            surge=s.tundish-s_previous_tundish;
        s_previous_tundish=s.tundish;s_tundish_ms=s.tundish_sample_ms;
    }
    const auto leak=ciq::leak_gpio_poll(now);
    auto r=empty_result();
    r.live_sample_ms=now;
    r.leak_known=leak.known;r.leak_adc=leak.adc;
    r.leak_wet=leak.wet;r.leak_alert=leak.wet;
    r.leak_count=leak.count;r.leak_last_ms=leak.last_wet_ms;
    r.hot_outlet=s.hot_outlet;r.cylinder_inlet=s.cylinder_inlet;
    r.mains_supply=s.mains_supply;r.tundish=s.tundish;
    r.tundish_surge_delta=surge;
    r.flow_known=flow.known;r.flow_active=flow.known&&flow.active;
    r.flow_edge_ms=flow.edge_ms;r.flow_sequence=flow.sequence;
    r.flow_raw_high=flow.raw_high;r.flow_raw_samples=flow.raw_samples;r.flow_raw_edges=flow.raw_edges;
    r.sample_ms=s.sample_ms;r.sensor_revision=s.config_revision;
    r.phase=static_cast<int>(g.phase);r.held=g.held;r.settling_timeout=g.timed_out;
    r.actual_usable_litres=value(g.raw);r.ha_reference_litres=value(reference);
    r.usable_litres=value(g.displayed);
    for(size_t i=0;i<ciq::comparison_count;++i) {
        r.comparison_raw_l[i]=value(comparisons[i].raw);
        r.comparison_gated_l[i]=value(comparisons[i].displayed);
    }
    r.snapshot_usable=g.held?r.usable_litres:NAN;
    r.valid=g.displayed.valid;r.initialized=true;
    if(r.valid){
        r.hot_pct=100*r.usable_litres/r.capacity_l;
        if(std::isfinite(s_shower)&&s_shower>0)r.showers_remaining=std::floor(r.usable_litres/s_shower);
        if(std::isfinite(s_bath)&&s_bath>0)r.baths_remaining=std::floor(r.usable_litres/s_bath);
    }
    ciq::ArchiveRecord record{};
    record.mono_ms=now;record.sample_ms=s.sample_ms;record.tundish_sample_ms=s.tundish_sample_ms;
    record.flow_edge_ms=flow.edge_ms;record.flow_sequence=flow.sequence;
    record.sensor_revision=s.config_revision;record.phase=static_cast<uint8_t>(r.phase);
    record.flags=(s.valid?ciq::sensor_valid:0)|(r.valid?ciq::estimate_valid:0)|
        (r.flow_known?ciq::flow_known:0)|(r.flow_active?ciq::flow_active:0)|
        (r.held?ciq::held:0)|(r.settling_timeout?ciq::settling_timeout:0);
    record.temperature_c[0]=r.hot_outlet;record.temperature_c[1]=r.cylinder_inlet;
    record.temperature_c[2]=r.mains_supply;record.temperature_c[3]=r.tundish;
    record.target_c=r.target_c;record.capacity_l=r.capacity_l;
    record.raw_l=r.actual_usable_litres;record.gated_l=r.usable_litres;
    record.reference_35c_l=r.ha_reference_litres;
    for(size_t i=0;i<ciq::comparison_count;++i) {
        record.comparison_raw_l[i]=r.comparison_raw_l[i];
        record.comparison_gated_l[i]=r.comparison_gated_l[i];
    }
    ciq::archive_observe(record);
    // Recovery time, cost and flow rate remain null until models are calibrated.
    xSemaphoreTake(s_mutex,portMAX_DELAY);s_result=r;xSemaphoreGive(s_mutex);
}
calc_result_t calc_get(void) {
    if(!s_mutex)return empty_result();
    xSemaphoreTake(s_mutex,portMAX_DELAY);auto r=s_result;xSemaphoreGive(s_mutex);
    const auto now=static_cast<uint64_t>(esp_timer_get_time()/1000);
    if(!r.initialized||now<r.live_sample_ms||now-r.live_sample_ms>2000){
        r.flow_known=false;r.flow_raw_samples=0;r.leak_known=false;r.leak_adc=-1;
        r.valid=false;r.phase=3;r.held=true;
        r.usable_litres=NAN;r.actual_usable_litres=NAN;r.ha_reference_litres=NAN;
    }
    return r;
}
