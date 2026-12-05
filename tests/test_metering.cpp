#include "metering.hpp"
#include <cassert>
using namespace ciq;
int main(){
    MeterState s;
    uint8_t a[]={0,0},mult[]={1,0},div[]={0xe8,3},v[]={230,0};
    assert(meter_attribute(s,zcl_electrical,0x0508,0x21,a,2,100));
    assert(std::isnan(s.current_a(100))&&s.amps.known);
    assert(meter_attribute(s,zcl_electrical,0x0602,0x21,mult,2,100));
    assert(meter_attribute(s,zcl_electrical,0x0603,0x21,div,2,100));
    assert(s.current_a(100)==0&&std::isnan(s.current_a(20101)));
    assert(!meter_attribute(s,zcl_electrical,0x0508,0x29,v,2,101));
    assert(!meter_attribute(s,zcl_electrical,0x0508,0x21,v,1,101));
    assert(meter_attribute(s,zcl_electrical,0x0508,0x21,div,2,200));assert(s.current_a(200)==1);
    assert(meter_attribute(s,zcl_electrical,0x0603,0x21,mult,2,201));assert(std::isnan(s.current_a(201)));
    uint8_t neg[]={0x85,0xff};assert(meter_attribute(s,zcl_electrical,0x050b,0x29,neg,2,300));assert(s.watts.raw==-123);
    uint8_t counter[]={0xb1,0x06,0x01,0,0,0},em[]={1,0,0},ed[]={100,0,0},unit=0;
    assert(meter_attribute(s,zcl_meter,0,0x25,counter,6,500));
    assert(meter_attribute(s,zcl_meter,0x0301,0x22,em,3,500));
    assert(meter_attribute(s,zcl_meter,0x0302,0x22,ed,3,500));
    assert(std::isnan(s.energy_kwh(500)));
    assert(meter_attribute(s,zcl_meter,0x0300,0x30,&unit,1,500));assert(std::fabs(s.energy_kwh(500)-672.49)<1e-9);
    uint8_t off=0;assert(meter_attribute(s,zcl_onoff,0,0x10,&off,1,600));assert(s.relay.fresh(600,20000)&&s.relay.raw==0);
    uint8_t invalid=255;assert(!meter_attribute(s,zcl_onoff,0,0x10,&invalid,1,601));assert(!s.relay.known);
    uint8_t model[]={6,'T','S','0','0','0','1'};assert(meter_attribute(s,zcl_basic,5,0x42,model,sizeof(model),700));
    const char vendor[]="\x10_TZ3000_jsfzkftc";assert(meter_attribute(s,zcl_basic,4,0x42,vendor,sizeof(vendor),700));assert(s.moes());
}
