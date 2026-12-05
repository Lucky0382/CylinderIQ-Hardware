#include "fusion_candidate.hpp"
#include <cassert>
using namespace ciq;
static OutletTrial trial(uint64_t id,uint64_t transit){
    OutletTrial t;t.boot[0]=1;t.event_id=id;t.outlet_id=4;t.config_revision=2;t.use=TrialUse::training;
    t.start_ms=100;t.arrival_ms=100+transit;t.stop_ms=t.arrival_ms;
    t.total_ml=t.threshold_ml=2500;t.initial_mc=20000;t.source_mc=56000;t.threshold_mc=40000;
    t.constant_flow=t.isolated_path=t.aligned=true;return t;
}
int main(){
    OutletLedger l;assert(l.append(trial(1,20000)));assert(l.append(trial(2,30000)));assert(l.append(trial(3,40000)));
    OutletObservation o;o.outlet_id=4;o.config_revision=2;o.initial_mc=20000;o.source_mc=56000;o.threshold_mc=40000;o.isolated_path=o.aligned=true;
    auto p=fusion_estimate(l,o,{24000,26000,50000});
    assert(p.valid&&p.min_ml==4807&&p.estimate_ml==5000&&p.max_ml==5209&&p.rate_milli_lpm==6000);
    assert(!fusion_estimate(l,o,{19000,26000,50000}).valid);
    assert(!fusion_estimate(l,o,{24000,41000,50000}).valid);
    o.isolated_path=false;assert(!fusion_estimate(l,o,{24000,26000,50000}).valid);
    FusionRecord r;r.lock_crc=17;r.min_ml=p.min_ml;r.estimate_ml=p.estimate_ml;r.max_ml=p.max_ml;r.rate_milli_lpm=p.rate_milli_lpm;
    r.tau_ms=r.profile_tau_ms=40000;r.sensor_revision=4;r.ambient_mc=r.initial_mc=20000;r.recovery_start_mc=50000;
    r.training_mask=7;r.transit_lo=24000;r.transit_hi=26000;r.flow_start=1000;r.flow_stop=51000;
    r.arrival_first_seq=10;r.arrival_last_seq=11;r.recovery_first_seq=20;r.recovery_last_seq=30;r.model_first_seq=100;r.model_last_seq=200;
    FusionBytes b;assert(encode_fusion(r,b));FusionRecord d;
    assert(decode_fusion(b.data(),b.size(),17,d)&&d.estimate_ml==5000&&d.training_mask==7);
    assert(!decode_fusion(b.data(),b.size(),18,d));b[100]^=1;assert(!decode_fusion(b.data(),b.size(),17,d));
}
