#include "tap_event_ledger.hpp"
#include <cassert>
int main(){
    using namespace ciq;
    TapEventLedger ledger;
    TapEventRecord start{{1,2,3,4,5,6,7,8},{{1,1,1},100,1}};
    auto stop=start;stop.event={{1,1,2},200,2};
    auto invalidation=start;invalidation.event={{1,1,3},300,4};
    assert(ledger.check(stop)==TapAccept::missing_parent);
    assert(ledger.append_committed(start));assert(ledger.check(start)==TapAccept::duplicate);
    auto conflict=start;conflict.event.edge_ms++;
    assert(ledger.check(conflict)==TapAccept::conflict);
    assert(ledger.append_committed(stop));assert(ledger.append_committed(invalidation));
    auto other=start;other.ieee[0]=2;assert(ledger.append_committed(other));
    auto bad=stop;bad.ieee=other.ieee;bad.event.edge_ms=99;assert(ledger.check(bad)==TapAccept::invalid);
    auto b=encode_tap_record(start);TapEventRecord decoded;
    assert(decode_tap_record(b.data(),b.size(),decoded)&&same_event(start,decoded));
    b[0]^=1;assert(!decode_tap_record(b.data(),b.size(),decoded));
    char hex[103];tap_record_hex(start,hex);assert(parse_tap_record(hex,decoded)&&same_event(start,decoded));
    hex[2]='x';assert(!parse_tap_record(hex,decoded));
    TapEventLedger restored;
    for(size_t i=0;i<ledger.count();++i)assert(restored.append_committed(*ledger.at(i)));
    assert(restored.check(stop)==TapAccept::duplicate);
    for(uint64_t id=2;restored.count()<TapEventLedger::capacity;++id){
        auto r=start;r.event.key.id=id;assert(restored.append_committed(r));
    }
    auto extra=start;extra.event.key.id=UINT64_MAX;
    assert(restored.check(extra)==TapAccept::full);assert(restored.check(start)==TapAccept::duplicate);
}
