#include "draw_energy.hpp"
#include <cassert>
using namespace ciq;
static ArchiveRecord rec(uint64_t ms,double hot,double cold,uint64_t flow=0,bool active=false){
    ArchiveRecord r{};r.mono_ms=r.sample_ms=ms;r.sensor_revision=2;r.temperature_c[0]=hot;r.temperature_c[1]=cold;
    r.flags=sensor_valid|estimate_valid|flow_known|(active?flow_active:0);r.flow_sequence=flow;r.capacity_l=120;
    r.reference_35c_l=80;
    for(unsigned i=0;i<5;++i)r.comparison_raw_l[i]=r.comparison_gated_l[i]=60;
    return r;
}
int main(){
    DrawEnergy e(1000,5000,2,40);
    e.add(1,rec(0,30,10));e.add(2,rec(1000,30,10));e.add(3,rec(2000,50,10));
    e.add(4,rec(3000,50,10));e.add(5,rec(4000,50,10));e.add(6,rec(5000,50,10));
    const auto h=e.heat(4,5,6);assert(h.valid&&std::fabs(h.mean_delta_c-37.5)<0.0001);
    assert(std::fabs(h.kwh-5*37.5*water_kwh_per_l_kelvin)<1e-8);
    const auto s=e.source();assert(s.valid&&s.lower_ms==1000&&s.upper_ms==2000);
    const auto p=propagation(s,2500,3500);assert(p.valid&&p.lower_ms==500&&p.upper_ms==2500);
    assert(!propagation(s,1900,3500).valid);
    const auto v=energy_equivalent_l(h.kwh,42,h.mean_inlet_c);assert(v.valid&&std::fabs(v.litres-5*37.5/32)<1e-8);
    assert(!energy_equivalent_l(h.kwh,10,10).valid);
    DrawEnergy gap(1000,6000,2,40);gap.add(1,rec(1000,30,10));gap.add(2,rec(6000,50,10));assert(!gap.heat(4,5,6).valid);
    DrawComparison pair(1000,5000,2);pair.add(1,rec(900,50,10,0));pair.add(2,rec(2000,50,10,1,true));
    pair.add(3,rec(5000,50,10,2));assert(pair.result().valid);
    DrawComparison extra(1000,5000,2);extra.add(1,rec(900,50,10,0));extra.add(2,rec(6000,50,10,3,true));assert(!extra.result().valid);
}
