#include "calibration_session.hpp"
#include <cassert>
using namespace ciq;
int main(){
    CalibrationLock l;l.origin={{1,2,3,4,5,6,7,8},1,2};l.rom={0x28,1,2,3,4,5,6,0};
    for(unsigned i=0;i<256;++i){l.rom[7]=uint8_t(i);if(tapiq::wire_rom_valid(l.rom))break;}
    auto& t=l.trial;t.boot[0]=1;t.event_id=1;t.outlet_id=4;t.config_revision=2;t.start_ms=100;t.arrival_ms=30000;t.stop_ms=40000;
    t.use=TrialUse::holdout;t.aligned=t.constant_flow=t.isolated_path=true;t.initial_mc=20000;t.source_mc=56000;t.threshold_mc=40000;
    l.start_leaf_ms=10;l.arrival_leaf_ms=29910;l.stop_leaf_ms=39910;l.uncertainty_ms=50;
    l.predicted_ml=3000;l.predicted_rate_milli_lpm=4500;l.training_count=3;
    CalibrationBytes b;assert(encode_calibration(l,b));CalibrationLock d;
    assert(decode_calibration(b.data(),b.size(),d)&&d.predicted_ml==3000&&same_origin(l.origin,d.origin));
    auto m=CalibrationTruth{3200,2400};const auto crc=uint32_t(outlet_get(b.data()+152,4));auto truth=encode_truth(m,crc);
    CalibrationTruth got;assert(decode_truth(truth.data(),truth.size(),crc,got)&&got.total_ml==3200);
    assert(!decode_truth(truth.data(),truth.size(),crc+1,got));assert(!training_eligible(measured_trial(d,m)));
    b[10]^=1;assert(!decode_calibration(b.data(),b.size(),d));
    auto mismatch=l;mismatch.rom[1]^=1;assert(!compatible_mapping(l,mismatch));mismatch.trial.config_revision++;assert(compatible_mapping(l,mismatch));
    l.trial.total_ml=1;assert(!encode_calibration(l,b));
}
