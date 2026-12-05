#include "meter_archive_wire.hpp"
#include <cassert>
using namespace ciq;
static MeterRecord counter(uint64_t raw,uint64_t seq){
    MeterRecord r;r.ieee={1,2,3,4,5,6,7,8};r.boot=1;r.seq=seq;r.rx_ms=seq*1000;
    r.cluster=zcl_meter;r.attribute=0;r.type=0x25;r.width=6;r.flags=7;r.role=1;r.role_revision=3;r.origin=1;r.scale={1,100};
    tapiq::put_le(r.raw.data(),raw,6);return r;
}
int main(){
    auto a=counter(1000,1),b=counter(1012,5);
    MeterBytes bytes{};assert(encode_meter_record(a,bytes));char h[137];meter_hex(bytes,h);
    MeterRecord d;assert(parse_meter_hex(h,bytes,d)&&read_le(d.raw.data(),6)==1000&&d.scale.divisor==100);
    bytes[5]^=1;assert(!decode_meter_record(bytes.data(),bytes.size(),d));
    auto delta=meter_counter_delta(a,b,true);assert(delta.quality==CounterQuality::candidate&&delta.raw_delta==12&&std::fabs(delta.kwh-.12)<1e-8);
    assert(meter_counter_delta(a,b,false).quality==CounterQuality::discontinuity);
    b=counter(999,5);assert(meter_counter_delta(a,b,true).quality==CounterQuality::regression);
    b=counter(1000,5);assert(meter_counter_delta(a,b,true).kwh==0);
    b.boot=2;assert(meter_counter_delta(a,b,true).quality==CounterQuality::discontinuity);
    b=counter(1001,5);b.scale.divisor=1000;assert(meter_counter_delta(a,b,true).quality==CounterQuality::discontinuity);
    b=counter(0xffffffffffffULL,5);b.flags=6;assert(encode_meter_record(b,bytes)&&!counter_known(b));
    b.type=0x21;assert(!encode_meter_record(b,bytes));
    MeterRecord relay=a;relay.cluster=zcl_onoff;relay.attribute=0;relay.type=0x10;relay.width=1;relay.raw={1,0,0,0,0,0};relay.scale={};
    assert(encode_meter_record(relay,bytes));relay.raw[3]=1;assert(!encode_meter_record(relay,bytes));
}
