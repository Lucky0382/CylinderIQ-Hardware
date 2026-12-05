#include "flow_correlation.hpp"
#include <cassert>
using namespace ciq;
static ArchiveRecord rec(uint64_t ms,bool active,uint64_t seq,uint64_t edge){
    ArchiveRecord r{};r.mono_ms=ms;r.flags=flow_known|(active?flow_active:0);r.flow_sequence=seq;r.flow_edge_ms=edge;r.sensor_revision=3;return r;
}
int main(){
    FlowCorrelation f(10000,20000,140000);
    f.add(1,rec(7000,false,2,1000));f.add(2,rec(10050,true,3,10000));f.add(3,rec(20050,false,4,20000));
    for(unsigned i=0;i<4;++i)f.add(4+i,rec(50000+i*30000,false,4,20000));
    auto r=f.result();assert(r.quality==FlowQuality::matched&&r.start_ms==10000&&r.stop_ms==20000&&r.sensor_revision==3);
    FlowCorrelation extra(10000,20000,140000);extra.add(1,rec(7000,false,2,1000));extra.add(2,rec(10050,true,3,10000));extra.add(3,rec(20050,false,4,20000));extra.add(4,rec(30050,true,5,30000));
    assert(extra.result().quality==FlowQuality::additional_flow);
    FlowCorrelation gap(10000,20000,140000);gap.add(1,rec(7000,false,2,1000));gap.add(2,rec(10050,true,5,10000));assert(gap.result().quality==FlowQuality::gap);
    FlowCorrelation pending(10000,20000,140000);pending.add(1,rec(7000,false,2,1000));pending.add(2,rec(10050,true,3,10000));assert(pending.result().quality==FlowQuality::insufficient);
    FlowCorrelation wrong(10000,20000,140000);wrong.add(1,rec(7000,false,2,1000));wrong.add(2,rec(14050,true,3,14000));assert(wrong.result().quality==FlowQuality::mismatch);
}
