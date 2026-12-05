#include "outlet_thermal.hpp"
#include <cassert>
using namespace ciq;
int main(){
    OutletThermal t(10000,30000,OutletPath::hot,40,20);
    t.add({1,9000,22,true});t.add({2,11000,25,true});t.add({3,13000,35,true});t.add({4,15000,45,true});
    auto a=t.arrival();assert(a.quality==ThermalQuality::valid&&a.lower_ms==13000&&a.upper_ms==15000&&a.estimate_ms==14000&&a.initial_c==22);
    t.add({5,30000,60,true});
    for(unsigned i=1;i<=10;++i)t.add({5+i,30000+i*5000,20+40*std::exp(-double(i*5)/40),true});
    auto c=t.cooling();assert(c.quality==ThermalQuality::valid&&std::fabs(c.tau_s-40)<0.01&&c.r2>0.999);
    OutletThermal cold(1000,10000,OutletPath::cold,20,25);
    cold.add({1,900,25,true});cold.add({2,2000,22,true});cold.add({3,4000,18,true});
    assert(cold.arrival().quality==ThermalQuality::valid);
    cold.add({4,10000,10,true});
    for(unsigned i=1;i<=8;++i)cold.add({4+i,10000+i*5000,25-15*std::exp(-double(i*5)/40),true});
    assert(cold.cooling().quality==ThermalQuality::valid);
    OutletThermal gap(1000,10000,OutletPath::hot,40,20);
    gap.add({1,900,20,true});gap.add({3,2000,50,true});assert(gap.arrival().quality==ThermalQuality::gap);
    OutletThermal warm(1000,10000,OutletPath::hot,40,20);
    warm.add({1,900,45,true});warm.add({2,2000,50,true});assert(warm.arrival().quality==ThermalQuality::already_crossed);
    OutletThermal reheat(1000,10000,OutletPath::hot,40,20);
    reheat.add({1,900,20,true});reheat.add({2,2000,45,true});reheat.add({3,10000,60,true});
    reheat.add({4,15000,50,true});reheat.add({5,20000,55,true});assert(reheat.cooling().quality==ThermalQuality::reheated);
    OutletThermal invalid(1000,10000,OutletPath::hot,40,20);
    invalid.add({1,900,20,true});invalid.add({2,2000,0,false});assert(invalid.arrival().quality==ThermalQuality::gap);
}
