#include "device_inventory.hpp"
#include <cassert>
using namespace ciq;
int main(){
    DeviceInventory d;Ieee a{{1}},b{{2}};
    assert(!d.announce({},1,0));assert(!d.announce(a,0,0));
    assert(d.announce(a,0x1234,10));assert(d.announce(a,0x2345,20));assert(d.count()==1);
    assert(d.at(0)->address==0x2345);
    assert(d.announce(b,0x2345,30));assert(d.count()==2&&!d.at(0)->address_known&&d.at(1)->address_known);
    assert(d.announce(a,0x3456,40));assert(d.at(0)->address_known&&d.at(0)->address==0x3456);
    for(unsigned i=3;i<=32;++i){Ieee id{{uint8_t(i)}};assert(d.announce(id,uint16_t(0x4000+i),50));}
    assert(!d.announce(Ieee{{33}},0x5000,60));assert(d.count()==32);
    assert(std::isnan(current(1000,{})));assert(current(1000,{1,1000})==1);
    assert(voltage(2300,{1,10})==230);assert(power(-123,{1,1})==-123);
    assert(std::isnan(power(INT16_MIN,{1,1})));assert(std::isnan(voltage(0xffff,{1,1})));
    assert(energy(67249,{1,100})==672.49);assert(std::isnan(energy(0xffffffffffffULL,{1,100})));
}
