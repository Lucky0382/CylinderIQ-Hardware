#include "raw_sample.hpp"
#include <cassert>
using namespace ciq;
int main() {
    RawSample r{};r.rom[0]=0x28;r.sensor_revision=7;r.offset_c=-0.125f;r.role=2;
    auto a=finish_raw(r,1000,1020,true,true,true,21.125f);
    assert(a.quality==RawQuality::valid&&a.raw_c==21.125f&&a.offset_c==-0.125f);
    assert(a.rom[0]==0x28&&a.sensor_revision==7&&a.conversion_ms==1000&&a.read_ms==1020);
    a=finish_raw(r,1000,1020,true,false,false,21.125f);
    assert(a.quality==RawQuality::crc_error&&std::isnan(a.raw_c));
    a=finish_raw(r,0,1000,false,false,true,21.125f);
    assert(a.quality==RawQuality::conversion_error&&std::isnan(a.raw_c));
    a=finish_raw(r,1000,1020,true,true,true,126);
    assert(a.quality==RawQuality::read_error&&std::isnan(a.raw_c));
    a=finish_raw(r,1000,1020,true,false,true,20);
    assert(a.quality==RawQuality::read_error&&std::isnan(a.raw_c));
}
