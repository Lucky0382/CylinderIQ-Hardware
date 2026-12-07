#include "leak_input.hpp"
#include <cassert>
int main(){
    ciq::LeakInput l;
    assert(!l.update(false,-1,0).known);
    assert(!l.update(true,4095,100).known);
    for(uint64_t t=200;t<2100;t+=100)assert(!l.update(true,4095,t).known);
    auto s=l.update(true,4095,2100);assert(s.known&&!s.wet);
    s=l.update(true,2000,2200);assert(s.known&&s.wet&&s.count==1&&s.last_wet_ms==2200);
    s=l.update(true,3300,2300);assert(s.known&&s.wet);
    s=l.update(false,-1,2400);assert(!s.known&&s.wet);
    s=l.update(true,3300,2500);assert(!s.known&&s.wet);
    s=l.update(true,4095,2600);assert(!s.known&&s.wet);
    for(uint64_t t=2700;t<4600;t+=100)assert(l.update(true,4095,t).wet);
    s=l.update(true,4095,4600);assert(s.known&&!s.wet);
    s=l.update(true,3199,4700);assert(s.wet&&s.count==2);
    s=l.update(true,4100,4800);assert(!s.known&&s.wet);
    s=l.update(true,4095,50);assert(!s.known&&!s.wet&&s.count==0);
}
