#include "energy_budget.hpp"
#include <cassert>
using namespace ciq;
static ArchiveRecord sample_at(uint64_t ms,uint64_t seq,bool active,uint64_t edge){
    ArchiveRecord r{};r.mono_ms=ms;r.flow_sequence=seq;r.flow_edge_ms=edge;r.flags=flow_known|(active?flow_active:0);
    r.sensor_revision=2;r.capacity_l=120;r.target_c=42;return r;
}
int main(){
    const ScenarioRange initial{2,3,4};
    auto r=energy_budget({.9,1,1.1},{.1,.2,.3},{.9,.95,1},{.96,1.2,1.44},3600000,&initial);
    assert(r.valid&&r.final_known&&std::fabs(r.change.mid-.7)<1e-8&&std::fabs(r.change.lo-.45)<1e-8&&std::fabs(r.change.hi-.96)<1e-8);
    assert(std::fabs(r.final.mid-3.7)<1e-8);
    r=energy_budget({0,0,0},{1,1,1},{1,1,1},{0,0,0},1000);assert(r.valid&&!r.final_known&&r.change.mid==-1);
    assert(!energy_budget({0,0,0},{0,0,0},{.8,1,1.1},{0,0,0},1000).valid);
    BudgetFlowWindow w(1000,6000,2000,4000);
    w.add(1,sample_at(1000,0,false,0));w.add(2,sample_at(2100,1,true,2000));w.add(3,sample_at(4100,2,false,4000));w.add(4,sample_at(6000,2,false,4000));
    assert(w.valid()&&w.first_seq()==1&&w.last_seq()==4&&w.revision()==2);
    BudgetFlowWindow idle(1000,6000);idle.add(1,sample_at(1000,0,false,0));idle.add(2,sample_at(3500,0,false,0));idle.add(3,sample_at(6000,0,false,0));assert(idle.valid());
    BudgetFlowWindow extra(1000,6000);extra.add(1,sample_at(1000,0,false,0));extra.add(2,sample_at(2100,1,true,2000));assert(!extra.valid());
    BudgetFlowWindow gap(1000,6000);gap.add(1,sample_at(1000,0,false,0));gap.add(3,sample_at(3500,0,false,0));assert(!gap.valid());
}
