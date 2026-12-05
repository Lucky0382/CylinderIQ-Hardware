#include "report_plan.hpp"
#include <cassert>
using namespace ciq;
int main(){
    ReportingPlan p;
    for(const auto& r:p.records)assert(valid_report(r));
    assert(p.records[2].attribute==0x0508&&p.records[2].change==50);
    assert(p.records[4].type==0x25&&p.records[4].change==257);
    auto r=p.records[2];r.min_s=11;assert(!valid_report(r));
    r=p.records[3];r.change=32768;assert(!valid_report(r));
    r=p.records[4];r.change=0xffffffffffffULL;assert(!valid_report(r));
    r=p.records[0];r.change=1;assert(!valid_report(r));
    assert(tuya_basic_read[5]==0xfffe);
    SetupProgress s;assert(s.due(0));s.submitted(0);assert(!s.due(2999));
    for(uint64_t n=1;n<8;++n){assert(s.due(n*3000));s.submitted(n*3000);}
    assert(s.next==8&&!s.due(100000));s=SetupProgress{};assert(s.due(100000));
}
