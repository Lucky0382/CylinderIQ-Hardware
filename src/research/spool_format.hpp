#pragma once
#include "archive_record.hpp"
#include "raw_sample.hpp"
#include <array>
#include <algorithm>
#include <cstring>
#include <limits>
namespace ciq {
constexpr size_t spool_sector_size=4096,spool_header_size=80,spool_crc_offset=4088,spool_commit_offset=4092;
constexpr size_t spool_payload_max=181;
enum class SpoolStream:uint8_t {model=1,raw=2,tap=3,clock=4,meter=5};
inline void spool_put(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(8*i));}
inline uint64_t spool_get(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(8*i);return v;}
inline uint32_t spool_crc(const uint8_t* p,size_t n){
    uint32_t crc=0xffffffffu;for(size_t i=0;i<n;++i){crc^=p[i];for(unsigned j=0;j<8;++j)crc=(crc>>1)^((crc&1)?0xedb88320u:0u);}return ~crc;
}
inline void spool_float(uint8_t* p,float f){
    static_assert(sizeof(float)==4&&std::numeric_limits<float>::is_iec559,"IEEE754 binary32 required");
    uint32_t u=0x7fc00000u;if(std::isfinite(f))std::memcpy(&u,&f,4);spool_put(p,u,4);
}
struct SpoolItem {SpoolStream stream{};uint64_t seq=0;uint16_t size=0;std::array<uint8_t,spool_payload_max> payload{};};
inline bool spool_item_valid(SpoolStream stream,uint64_t seq,size_t size){
    if(!seq)return false;
    switch(stream){
        case SpoolStream::model:return size==125;
        case SpoolStream::raw:return size==43;
        case SpoolStream::tap:return size>=99&&size<=181;
        case SpoolStream::clock:return size==80;
        case SpoolStream::meter:return size==76;
        default:return false;
    }
}
inline SpoolItem spool_model(uint64_t seq,const ArchiveRecord& r){
    SpoolItem x;x.stream=SpoolStream::model;x.seq=seq;x.size=125;auto* p=x.payload.data();
    const uint64_t a[]={r.mono_ms,r.sample_ms,r.tundish_sample_ms,r.flow_edge_ms,r.flow_sequence};
    for(unsigned i=0;i<5;++i)spool_put(p+8*i,a[i],8);
    spool_put(p+40,r.sensor_revision,4);spool_put(p+44,r.reasons,2);spool_put(p+46,r.flags,2);p[48]=r.phase;
    for(unsigned i=0;i<4;++i)spool_float(p+49+4*i,r.temperature_c[i]);
    const float b[]={r.target_c,r.capacity_l,r.raw_l,r.gated_l,r.reference_35c_l};
    for(unsigned i=0;i<5;++i)spool_float(p+65+4*i,b[i]);
    for(unsigned i=0;i<5;++i){spool_float(p+85+4*i,r.comparison_raw_l[i]);spool_float(p+105+4*i,r.comparison_gated_l[i]);}
    return x;
}
inline SpoolItem spool_raw(uint64_t seq,const RawSample& r){
    SpoolItem x;x.stream=SpoolStream::raw;x.seq=seq;x.size=43;auto* p=x.payload.data();
    spool_put(p,r.conversion_ms,8);spool_put(p+8,r.read_ms,8);spool_put(p+16,r.sensor_revision,4);spool_put(p+20,r.interval_ms,4);
    std::copy_n(r.rom,8,p+24);p[32]=r.role;p[33]=r.flags;p[34]=uint8_t(r.quality);spool_float(p+35,r.raw_c);spool_float(p+39,r.offset_c);
    return x;
}
inline SpoolItem spool_frame(SpoolStream stream,uint64_t seq,uint64_t receipt,const uint8_t* bytes,size_t n){
    SpoolItem x;if(!bytes||n>spool_payload_max-8||!spool_item_valid(stream,seq,n+8))return x;
    x.stream=stream;x.seq=seq;x.size=uint16_t(n+8);spool_put(x.payload.data(),receipt,8);std::copy_n(bytes,n,x.payload.data()+8);return x;
}
using SpoolSector=std::array<uint8_t,spool_sector_size>;
enum class SectorState:uint8_t {empty,torn,valid};
constexpr uint32_t spool_marker=0x54494d43u; // bytes CMIT
class SegmentBuilder {
public:
    void start(const uint8_t* boot,const uint8_t* firmware,uint32_t slot){
        data_.fill(0xff);auto* p=data_.data();p[0]='I';p[1]='Q';p[2]='S';p[3]='P';p[4]=1;
        p[5]=p[6]=p[7]=0;std::copy_n(boot,16,p+8);std::copy_n(firmware,32,p+24);spool_put(p+56,slot,4);
        std::fill(p+60,p+80,0);used_=spool_header_size;count_=0;
    }
    bool append(const SpoolItem& x){
        if(!spool_item_valid(x.stream,x.seq,x.size)||used_+12+x.size>spool_crc_offset)return false;
        auto* p=data_.data()+used_;p[0]=uint8_t(x.stream);p[1]=1;spool_put(p+2,x.size,2);spool_put(p+4,x.seq,8);
        std::copy_n(x.payload.data(),x.size,p+12);used_+=12+x.size;++count_;return true;
    }
    unsigned count()const{return count_;}
    void assign_slot(uint32_t slot){spool_put(data_.data()+56,slot,4);}
    const SpoolSector& finish(uint64_t queue_drops){
        auto* p=data_.data();spool_put(p+60,used_,2);spool_put(p+62,count_,2);spool_put(p+64,queue_drops,8);
        spool_put(p+spool_crc_offset,spool_crc(p,spool_crc_offset),4);spool_put(p+spool_commit_offset,spool_marker,4);
        return data_;
    }
private:
    SpoolSector data_{};size_t used_=spool_header_size;unsigned count_=0;
};
inline SectorState inspect_sector(const SpoolSector& b,uint32_t slot){
    if(std::all_of(b.begin(),b.end(),[](uint8_t x){return x==0xff;}))return SectorState::empty;
    const auto* p=b.data();
    if(p[0]!='I'||p[1]!='Q'||p[2]!='S'||p[3]!='P'||p[4]!=1||p[5]||p[6]||p[7]||
       spool_get(p+56,4)!=slot||spool_get(p+spool_commit_offset,4)!=spool_marker||
       spool_get(p+spool_crc_offset,4)!=spool_crc(p,spool_crc_offset))return SectorState::torn;
    const auto used=spool_get(p+60,2),count=spool_get(p+62,2);
    if(used<spool_header_size||used>spool_crc_offset||!count)return SectorState::torn;
    for(size_t i=72;i<80;++i)if(p[i])return SectorState::torn;
    size_t off=spool_header_size;uint64_t parsed=0;
    while(off<used){
        if(used-off<12||p[off+1]!=1)return SectorState::torn;
        const auto n=spool_get(p+off+2,2),seq=spool_get(p+off+4,8);
        if(n>used-off-12||!spool_item_valid(static_cast<SpoolStream>(p[off]),seq,n))return SectorState::torn;
        off+=12+size_t(n);++parsed;
    }
    if(parsed!=count)return SectorState::torn;
    for(size_t i=used;i<spool_crc_offset;++i)if(p[i]!=0xff)return SectorState::torn;
    return SectorState::valid;
}
}
