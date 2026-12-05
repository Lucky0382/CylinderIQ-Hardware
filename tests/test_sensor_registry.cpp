#include "sensor_registry.hpp"
#include <cassert>
using namespace ciq;
static Rom rom(unsigned n) {
    Rom r{{0x28,static_cast<uint8_t>(n),0,0,0,0,0,0}};
    for(unsigned c=0;c<256;++c) {
        r[7]=static_cast<uint8_t>(c);
        if(valid_rom(r)) return r;
    }
    assert(false);return {};
}
int main() {
    SensorRegistry reg;
    Rom ids[32];for(unsigned i=0;i<32;++i)ids[i]=rom(i);
    assert(reg.discover(ids,32));
    assert(reg.count()==32 && reg.at(32)==nullptr);
    assert(reg.find(ids[0])->role==Role::unassigned);
    assert(reg.assign(ids[0],Role::hot_outlet));
    assert(!reg.assign(ids[1],Role::hot_outlet));
    assert(reg.assign(ids[1],Role::cylinder_inlet));
    assert(reg.record(ids[0],55,1000,true));
    assert(SensorRegistry::quality(*reg.find(ids[0]),2000,3000)==Quality::valid);
    assert(SensorRegistry::quality(*reg.find(ids[0]),4001,3000)==Quality::stale);
    assert(!reg.record(ids[0],55,5000,false));
    assert(SensorRegistry::quality(*reg.find(ids[0]),5000,3000)==Quality::crc_error);
    assert(reg.discover(ids+1,31));
    assert(reg.assigned(Role::hot_outlet)->rom==ids[0]);
    assert(!reg.assigned(Role::hot_outlet)->present);
    assert(reg.discover(ids,32));
    assert(!reg.find(ids[0])->has_sample);
    assert(reg.configure(ids[0],false,true,0.2,1000));
    assert(!reg.record(ids[0],50,6000,true));
    assert(SensorRegistry::quality(*reg.find(ids[0]),6000,3000)==Quality::disabled);
    auto extra=rom(32);assert(!reg.discover(&extra,1));assert(reg.count()==32);
    auto bad=ids[0];bad[7]^=1;assert(!reg.discover(&bad,1));assert(reg.find(ids[1])->present);
}
