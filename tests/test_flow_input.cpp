#include "flow_input.hpp"
#include <cassert>
using namespace ciq;
int main() {
    FlowInput f;
    assert(!f.update(true,0).known);
    auto r=f.update(true,50);assert(r.known && !r.active && !r.changed);
    f.update(false,60);f.update(true,80);
    r=f.update(true,130);assert(!r.active && !r.changed);
    assert(r.raw_high&&r.raw_samples==5&&r.raw_edges==2&&r.sequence==0);
    f.update(false,150);
    r=f.update(false,200);assert(r.active && r.changed && r.edge_ms==150 && r.sequence==1);
    r=f.update(false,210);assert(!r.changed && r.active);
    f.update(true,220);r=f.update(true,270);assert(!r.active && r.changed && r.sequence==2);
    assert(r.raw_high&&r.raw_edges==4&&r.raw_samples==10);
    FlowInput boot;
    boot.update(false,0);r=boot.update(false,50);assert(r.known && r.active && !r.changed);
    r=f.update(true,1);assert(!r.known);
}
