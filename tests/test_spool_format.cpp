#include "spool_format.hpp"
#include <cassert>
using namespace ciq;
int main(){
    SpoolSector empty;empty.fill(0xff);assert(inspect_sector(empty,0)==SectorState::empty);
    uint8_t boot[16]{1},fw[32]{2};
    SegmentBuilder b;b.start(boot,fw,7);
    ArchiveRecord r{};r.mono_ms=123;r.temperature_c[0]=42.5f;r.raw_l=NAN;
    auto m=spool_model(5,r);assert(m.size==125&&spool_get(m.payload.data(),8)==123);
    assert(spool_get(m.payload.data()+49,4)==0x422a0000u);
    RawSample raw;raw.rom[0]=0x28;auto v=spool_raw(6,raw);assert(v.size==43&&spool_get(v.payload.data()+35,4)==0x7fc00000u);
    assert(b.append(m)&&b.append(v));
    auto sector=b.finish(3);assert(inspect_sector(sector,7)==SectorState::valid&&spool_get(sector.data()+62,2)==2);
    assert(inspect_sector(sector,8)==SectorState::torn);
    auto cut=sector;std::fill(cut.begin()+spool_commit_offset,cut.end(),0xff);assert(inspect_sector(cut,7)==SectorState::torn);
    cut=sector;cut[100]^=1;assert(inspect_sector(cut,7)==SectorState::torn);
    b.start(boot,fw,8);unsigned n=0;while(b.append(m))++n;assert(n==29);
    assert(inspect_sector(b.finish(0),8)==SectorState::valid);
}
