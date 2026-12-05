#include "meter_interval.hpp"
#include <cassert>
using namespace ciq;
static MeterRecord base(uint64_t ms,uint64_t seq){
    MeterRecord r;r.ieee={1,2,3,4,5,6,7,8};r.boot=1;r.seq=seq;r.rx_ms=ms;r.role=1;r.role_revision=2;r.origin=1;r.flags=7;r.scale={1,1};return r;
}
static MeterRecord p(uint64_t ms,uint64_t seq,uint16_t w){
    auto r=base(ms,seq);r.cluster=zcl_electrical;r.attribute=0x050b;r.type=0x29;r.width=2;tapiq::put_le(r.raw.data(),w,2);return r;
}
static MeterRecord c(uint64_t ms,uint64_t seq,uint64_t value){
    auto r=base(ms,seq);r.cluster=zcl_meter;r.attribute=0;r.type=0x25;r.width=6;r.scale={1,1000};tapiq::put_le(r.raw.data(),value,6);return r;
}
int main(){
    const auto id=base(0,1).ieee;
    MeterInterval a(10000,30000,id,1,2);
    a.add(c(0,1,100));a.add(p(10000,2,3000));a.add(c(15000,3,110));a.add(p(20000,4,3000));a.add(c(25000,5,120));a.add(p(30000,6,3000));a.add(c(40000,7,130));
    auto r=a.result(true);assert(r.power_valid&&std::fabs(r.power_kwh-1.0/60)<1e-8&&r.heating_observed_ms==20000&&!r.idle_observed);
    assert(r.counter_valid&&std::fabs(r.counter_hi_kwh-.03)<1e-8&&std::fabs(r.counter_lo_kwh-.01)<1e-8);
    assert(!a.result(false).power_valid&&!a.result(false).counter_valid);
    MeterInterval idle(10000,20000,id,1,2);idle.add(p(9000,1,0));idle.add(p(21000,2,0));assert(idle.result(true).idle_observed);
    MeterInterval gap(10000,40000,id,1,2);gap.add(p(10000,1,3000));gap.add(p(40000,2,3000));assert(!gap.result(true).power_valid);
    MeterInterval reset(10000,30000,id,1,2);reset.add(c(0,1,100));reset.add(c(30000,2,10));assert(reset.result(true).regression&&!reset.result(true).counter_valid);
    MeterInterval changed(10000,30000,id,1,2);changed.add(p(10000,1,3000));auto q=p(20000,2,3000);q.role_revision=3;changed.add(q);changed.add(p(30000,3,3000));assert(!changed.result(true).power_valid);
}
