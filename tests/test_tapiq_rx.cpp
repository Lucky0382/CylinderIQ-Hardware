#include "tapiq_rx.hpp"
#include <cassert>
using namespace tapiq;
using namespace ciq;
static SampleRom rom(uint8_t id){SampleRom r{{0x28,id,2,3,4,5,6,0}};for(unsigned i=0;i<256;++i){r[7]=uint8_t(i);if(wire_rom_valid(r))return r;}assert(false);return {};}
int main(){
    TapReceiver rx;SampleBatch b;b.boot=1;b.seq=1;b.count=3;b.conversion_delta=760;b.scan_ok=true;
    for(uint8_t i=0;i<3;++i)b.readings[i]={rom(i),int16_t(100+i),0,770};
    SamplePart p{b,0},q{b,2};assert(rx.sample(p,1000)&&!rx.snapshot().sample_known);
    assert(rx.sample(q,1010)&&rx.snapshot().sample_known&&rx.snapshot().sample.seq==1);
    assert(rx.sample(q,1020)&&rx.snapshot().duplicates==1&&rx.snapshot().sample_rx_ms==1010);
    q.batch.readings[2].raw16++;assert(!rx.sample(q,1030)&&rx.snapshot().conflicts==1);
    p.batch.seq=2;assert(rx.sample(p,2000));p.batch.seq=3;q={p.batch,2};
    assert(rx.sample(p,3000)&&rx.sample(q,3010)&&rx.snapshot().abandoned==1&&rx.snapshot().gaps==1);
    p.batch.boot=2;p.batch.seq=1;assert(rx.sample(p,4000)&&!rx.snapshot().sample_known&&rx.snapshot().boot_changes==1&&rx.snapshot().abandoned==1);
    assert(!rx.sample(q,4010));q={p.batch,2};assert(rx.sample(q,4020)&&rx.snapshot().sample.boot==2);
    auto invalid=p;invalid.batch.boot=3;invalid.batch.readings[0].quality=255;
    assert(!rx.sample(invalid,4030)&&rx.snapshot().sample_known&&rx.snapshot().sample.boot==2);
    WireAmbient a{2,100,220,550,0};assert(rx.ambient(a,4050)&&rx.ambient(a,4060)&&rx.snapshot().ambient_rx_ms==4050);
    a.temp_tenths++;assert(!rx.ambient(a,4070));
    WireEvent e{{1,9,1},100,1};assert(rx.event(e,4080)&&rx.event(e,4090)&&rx.snapshot().event_rx_ms==4080);
}
