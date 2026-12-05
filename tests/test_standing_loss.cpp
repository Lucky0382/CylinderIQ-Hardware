#include "standing_loss.hpp"
#include <cassert>
using namespace ciq;
static ArchiveRecord point(uint64_t ms){
    ArchiveRecord r{};r.mono_ms=r.sample_ms=ms;r.flags=sensor_valid|estimate_valid|flow_known;
    r.capacity_l=120;r.target_c=42;r.sensor_revision=1;r.temperature_c[0]=50;r.temperature_c[1]=15;r.temperature_c[2]=12;
    r.reference_35c_l=80;for(unsigned i=0;i<5;++i)r.comparison_raw_l[i]=r.comparison_gated_l[i]=70;return r;
}
int main(){
    StandingObservation a(1000,1100,911000,911100);
    uint64_t seq=1;for(uint64_t ms=1000;ms<=912000;ms+=1000)a.add(seq++,point(ms));
    auto r=a.result();assert(r.quality==StandingQuality::observed&&r.first_ms==2000&&r.last_ms==911000);
    StandingObservation flow(1000,1100,911000,911100);flow.add(1,point(1000));auto f=point(2000);f.flow_sequence=2;flow.add(2,f);
    assert(flow.result().quality==StandingQuality::flow);
    StandingObservation gap(1000,1100,911000,911100);gap.add(1,point(1000));gap.add(3,point(2000));assert(gap.result().quality==StandingQuality::gap);
    StandingObservation change(1000,1100,911000,911100);change.add(1,point(1000));f=point(2000);f.capacity_l=125;change.add(2,f);
    assert(change.result().quality==StandingQuality::configuration);
    assert(std::fabs(declared_loss_scenario_kwh(1.38,3600000)-0.0575)<1e-8);
    assert(std::fabs(uniform_water_delta_c(1.38,120)-9.89)<0.02);
}
