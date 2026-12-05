#include "archive_record.hpp"
#include <cassert>
using namespace ciq;
int main(){
    ArchiveSampler s;
    ArchiveRecord r{};r.target_c=42;r.capacity_l=120;
    assert(s.observe(r)==initial);
    r.mono_ms=10;assert(!s.observe(r));
    r.mono_ms=50;r.flags=flow_known|flow_active;r.flow_sequence=1;r.flow_edge_ms=0;
    assert(s.observe(r)==flow_transition);
    r.mono_ms=1000;r.sample_ms=990;r.flags|=sensor_valid|estimate_valid;
    assert(s.observe(r)==(sample|model_transition));
    r.mono_ms=1010;assert(!s.observe(r));
    r.mono_ms=1020;r.tundish_sample_ms=1010;
    assert(s.observe(r)==auxiliary_sample);
    r.mono_ms=1100;r.phase=2;r.flags&=~flow_active;r.flow_sequence=2;
    assert(s.observe(r)==(flow_transition|model_transition));
    r.mono_ms=1200;r.sensor_revision=1;
    assert(s.observe(r)==config_change);
    r.mono_ms=31199;assert(!s.observe(r));
    r.mono_ms=31200;assert(s.observe(r)==heartbeat);
    r.mono_ms=31210;r.target_c=45;assert(s.observe(r)==config_change);
}
