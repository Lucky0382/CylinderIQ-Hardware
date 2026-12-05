#include "outlet_calibration.hpp"
#include <cassert>
using namespace ciq;
static OutletTrial trial(uint64_t id,uint64_t transit,TrialUse use=TrialUse::training){
    OutletTrial t;t.boot[0]=1;t.event_id=id;t.outlet_id=4;t.config_revision=2;
    t.use=use;t.start_ms=100;t.arrival_ms=100+transit;t.stop_ms=t.arrival_ms;
    t.total_ml=t.threshold_ml=2500;t.initial_mc=20000;t.source_mc=56000;t.threshold_mc=40000;
    t.constant_flow=t.isolated_path=t.aligned=true;return t;
}
int main(){
    OutletLedger l;auto t=trial(1,30000);assert(training_eligible(t));
    assert(measured_rate(t)==5);assert(l.append(t));assert(!l.append(t));
    assert(l.append(trial(2,20000)));assert(l.append(trial(3,40000,TrialUse::holdout)));
    OutletObservation o;o.outlet_id=4;o.config_revision=2;o.transit_ms=25000;
    o.initial_mc=20000;o.source_mc=56000;o.threshold_mc=40000;o.isolated_path=o.aligned=true;
    assert(!predict_outlet(l,o).valid);assert(l.append(trial(4,40000)));
    auto p=predict_outlet(l,o);assert(p.valid&&p.training_count==3&&p.lpm==6&&p.effective_ml==2500);
    assert(p.min_trial_lpm==3.75&&p.max_trial_lpm==7.5);
    o.transit_ms=10000;assert(!predict_outlet(l,o).valid);o.transit_ms=25000;
    o.initial_mc=30000;assert(!predict_outlet(l,o).valid);o.initial_mc=20000;
    o.config_revision=3;assert(!predict_outlet(l,o).valid);o.config_revision=2;
    o.isolated_path=false;assert(!predict_outlet(l,o).valid);
    t=trial(5,30000);t.threshold_ml=0;assert(trial_valid(t)&&!training_eligible(t));
    t=trial(6,30000);t.stop_ms+=10000;assert(!training_eligible(t));
    t=trial(7,30000);t.arrival_ms=t.start_ms;assert(!trial_valid(t));
    t=trial(8,30000);t.path=OutletPath::cold;t.initial_mc=35000;t.source_mc=12000;t.threshold_mc=20000;
    assert(training_eligible(t));t.initial_mc=20500;assert(!training_eligible(t));
    for(uint64_t i=100;l.count()<outlet_trial_capacity;++i)assert(l.append(trial(i,30000)));
    assert(!l.append(trial(999,30000)));
}
