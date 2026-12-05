#include "outlet_codec.hpp"
#include <cassert>
using namespace ciq;
int main(){
    OutletLedger a,b;OutletTrial t;t.boot[0]=9;t.event_id=0x100000001ULL;t.outlet_id=4;t.config_revision=7;
    t.start_ms=0x100000010ULL;t.arrival_ms=t.start_ms+30000;t.stop_ms=t.arrival_ms+1000;
    t.total_ml=2600;t.threshold_ml=2500;t.initial_mc=-500;t.source_mc=56000;t.threshold_mc=40000;
    t.constant_flow=t.isolated_path=t.aligned=true;t.use=TrialUse::training;
    assert(a.append(t));t.event_id++;t.use=TrialUse::holdout;assert(a.append(t));
    OutletBytes bytes{};auto n=encode_outlets(a,bytes);assert(n==178);
    assert(decode_outlets(bytes.data(),n,b)&&b.count()==2);
    auto* r=b.at(0);assert(r->event_id==0x100000001ULL&&r->initial_mc==-500&&r->start_ms==0x100000010ULL);
    assert(r->threshold_ml==2500&&r->constant_flow&&r->config_revision==7&&training_eligible(*r));
    assert(!training_eligible(*b.at(1)));
    OutletBytes check{};assert(encode_outlets(b,check)==n&&bytes==check);
    bytes[25]^=1;assert(!decode_outlets(bytes.data(),n,b)&&b.count()==2);bytes[25]^=1;
    assert(!decode_outlets(bytes.data(),n-1,b));
    std::memcpy(bytes.data()+outlet_header+outlet_record,bytes.data()+outlet_header,outlet_record);
    outlet_put(bytes.data()+n-4,outlet_crc(bytes.data(),n-4),4);
    assert(!decode_outlets(bytes.data(),n,b)&&b.count()==2);
}
