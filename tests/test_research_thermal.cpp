#include "research_thermal.hpp"
#include <cassert>
#include <cmath>
using namespace ciq;
static ThermalSample sample(uint64_t t, double top=50, double bottom=20, double mains=15, bool fresh=true) {
    return {t,top,bottom,mains,fresh};
}
int main() {
    assert(ha_reference(50,20,true).litres == 60);
    assert(ha_reference(35,20,true).litres == 0);
    assert(ha_reference(40,41,true).litres == 0);
    assert(ha_reference(50,40,true).litres == 120);
    assert(ha_reference(40,8,true).litres == 19); // 18.75
    assert(ha_reference(50,18,true).litres == 56); // 56.25
    assert(ha_reference(50,2,true).litres == 38); // 37.5 ties to even
    assert(!ha_reference(50,20,false).valid);
    assert(!ha_reference(NAN,20,true).valid);
    assert(!ha_reference(50,200,true).valid);
    assert(thermal_estimate(50,20,true,50,120).litres == 0);
    assert(thermal_estimate(60,20,true,50,120).litres == 30);
    assert(thermal_estimate(55,20,true,50,120).litres > 17.14);
    assert(!thermal_estimate(60,20,true,NAN,120).valid);
    assert(!thermal_estimate(60,20,true,50,0).valid);
    FlowGate operating;
    auto op = operating.update(0,true,false,sample(0,60,20));
    assert(op.displayed.valid && op.displayed.litres == 30);
    op = operating.update(1000,true,true,sample(1000,65,20));
    assert(op.held && op.displayed.litres == 30 && op.raw.litres == 40);
    GateConfig legacy; legacy.target_c = 35;
    FlowGate gate(legacy);
    auto r = gate.update(0,true,false,sample(0));
    assert(r.displayed.valid && r.displayed.litres == 60);
    r=gate.update(1000,true,true,sample(1000,60,10));
    assert(r.held && r.displayed.litres==60 && r.raw.litres==60);
    r=gate.update(2000,true,true,sample(2000,55,10));
    assert(r.held && r.displayed.litres==60 && std::fabs(r.raw.litres-120.0*20/45)<1e-9);
    r=gate.update(3000,true,false,sample(3000,48,20));
    assert(r.phase==Phase::settling);
    for(uint64_t t=4000;t<23000;t+=1000) {
        r=gate.update(t,true,false,sample(t,48,20)); assert(r.held);
    }
    r=gate.update(23000,true,false,sample(23000,48,20));
    assert(!r.held && r.phase==Phase::idle && std::fabs(r.displayed.litres-120.0*13/28)<1e-9);
    r=gate.update(24000,true,true,sample(24000)); assert(r.held);
    r=gate.update(25000,true,false,sample(25000)); assert(r.held);
    r=gate.update(26000,true,true,sample(26000)); assert(r.held && std::fabs(r.displayed.litres-120.0*13/28)<1e-9);
    r=gate.update(27000,false,false,sample(27000)); assert(!r.displayed.valid);
    r=gate.update(28000,true,false,sample(28000)); assert(r.phase==Phase::settling);
    r=gate.update(32000,true,false,sample(28000)); assert(!r.raw.valid && !r.displayed.valid);
    r=gate.update(268000,true,false,sample(268000)); assert(r.timed_out && !r.displayed.valid);
    FlowGate boot;
    r=boot.update(0,true,true,sample(0)); assert(r.held && !r.displayed.valid);
    FlowGate drift;
    drift.update(0,true,false,sample(0)); drift.update(1000,true,true,sample(1000));
    drift.update(2000,true,false,sample(2000));
    for(uint64_t t=3000;t<=30000;t+=1000) {
        r=drift.update(t,true,false,sample(t,50+(t-2000)/10000.0)); assert(r.held);
    }
    assert(average_flow_lpm(2.5,30000).lpm==5);
    assert(!average_flow_lpm(2.5,0).valid);
    assert(!average_flow_lpm(-1,1000).valid);
}
