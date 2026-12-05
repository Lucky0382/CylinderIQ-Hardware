#include "recovery_profile.hpp"
#include <cassert>
using namespace ciq;
int main(){
    RecoveryEvidence e;e.lock_crc=17;e.tau_ms=40000;e.r2_ppm=950000;e.samples=5;e.ambient_mc=20000;e.start_mc=50000;e.end_mc=35000;
    e.first_leaf_ms=30000;e.last_leaf_ms=50000;e.first_sample_seq=10;e.last_sample_seq=14;
    e.flow_start_ms=10000;e.flow_stop_ms=25000;e.flow_start_seq=2;e.flow_stop_seq=3;e.model_first_seq=100;e.model_last_seq=200;e.sensor_revision=4;
    RecoveryBytes b;assert(encode_recovery(e,b));RecoveryEvidence d;
    assert(decode_recovery(b.data(),b.size(),17,d)&&d.tau_ms==40000&&d.flow_stop_ms==25000);
    assert(!decode_recovery(b.data(),b.size(),18,d));b[20]^=1;assert(!decode_recovery(b.data(),b.size(),17,d));
    RecoveryAggregate a;a.add(38000);a.add(40000);assert(!a.result().valid);a.add(42000);assert(a.result().valid&&a.result().median_ms==40000);
    a.add(90000);assert(!a.result().valid);
}
