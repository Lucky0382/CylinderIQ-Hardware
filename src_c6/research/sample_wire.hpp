#pragma once
#include "tapiq_wire.hpp"
#include <algorithm>
namespace tapiq {
// Private bench cluster, not a registered manufacturer code.
constexpr uint16_t sample_cluster=0xfc01;
constexpr uint8_t sample_command=1,ambient_command=3;
constexpr uint16_t no_conversion=0xffff;
using SampleRom=std::array<uint8_t,8>;
struct WireReading {SampleRom rom{};int16_t raw16=0;uint8_t quality=1;uint16_t read_delta=0;};
inline bool same_reading(const WireReading& a,const WireReading& b){
    return a.rom==b.rom&&a.raw16==b.raw16&&a.quality==b.quality&&a.read_delta==b.read_delta;
}
inline bool wire_rom_valid(const SampleRom& r){
    uint8_t c=0;for(size_t i=0;i<7;++i){c^=r[i];for(unsigned b=0;b<8;++b)c=(c>>1)^((c&1)?0x8c:0);}
    return r[0]==0x28&&c==r[7];
}
struct SampleBatch {
    uint64_t boot=0,seq=0,attempt_ms=0;
    uint16_t conversion_delta=no_conversion;
    uint8_t count=0;bool scan_ok=false;
    std::array<WireReading,3> readings{};
};
inline bool sample_header_valid(const SampleBatch& b){
    return b.boot&&b.seq&&b.count<=3&&b.attempt_ms<=UINT64_MAX-65535&&
           (b.count||b.conversion_delta==no_conversion);
}
inline bool reading_valid(const SampleBatch& b,const WireReading& r){
    if(!wire_rom_valid(r.rom)||r.quality>4||r.read_delta==no_conversion)return false;
    if(b.conversion_delta==no_conversion)return r.quality==4&&r.raw16==0;
    if(r.read_delta<b.conversion_delta||r.quality==4)return false;
    return r.quality==0?r.raw16>=-880&&r.raw16<=2000:r.raw16==0;
}
inline bool batch_valid(const SampleBatch& b){
    if(!sample_header_valid(b))return false;
    for(size_t i=0;i<b.count;++i){
        if(!reading_valid(b,b.readings[i]))return false;
        for(size_t j=0;j<i;++j)if(b.readings[i].rom==b.readings[j].rom)return false;
    }
    return true;
}
struct SampleFrame {std::array<uint8_t,61> bytes{};size_t size=0;};
struct SamplePart {SampleBatch batch{};uint8_t first=0;};
inline uint8_t part_count(uint8_t total,uint8_t first){return uint8_t(std::min(2,int(total)-int(first)));}
inline bool valid_first(uint8_t count,uint8_t first){return first==0||(count==3&&first==2);}
inline bool encode_sample(const SampleBatch& b,uint8_t first,SampleFrame& out){
    if(!batch_valid(b)||!valid_first(b.count,first))return false;
    SampleFrame f;auto* p=f.bytes.data();p[0]=wire_version;p[1]=sample_command;
    put_le(p+2,b.boot,8);put_le(p+10,b.seq,8);put_le(p+18,b.attempt_ms,8);
    put_le(p+26,b.conversion_delta,2);p[28]=b.count;p[29]=first;p[30]=b.scan_ok?1:0;
    const auto n=part_count(b.count,first);
    for(uint8_t i=0;i<n;++i){const auto& r=b.readings[first+i];auto* q=p+31+i*13;
        std::copy(r.rom.begin(),r.rom.end(),q);put_le(q+8,uint16_t(r.raw16),2);q[10]=r.quality;put_le(q+11,r.read_delta,2);}
    const size_t end=31+n*13;put_le(p+end,wire_crc(p,end),4);f.size=end+4;out=f;return true;
}
inline bool decode_sample(const uint8_t* p,size_t n,SamplePart& out){
    if(!p||n<35||n>61||p[0]!=wire_version||p[1]!=sample_command||p[28]>3||
       !valid_first(p[28],p[29])||p[30]>1)return false;
    const auto count=part_count(p[28],p[29]);const size_t end=31+count*13;
    if(n!=end+4||get_le(p+end,4)!=wire_crc(p,end))return false;
    SamplePart x;auto& b=x.batch;b.boot=get_le(p+2,8);b.seq=get_le(p+10,8);b.attempt_ms=get_le(p+18,8);
    b.conversion_delta=uint16_t(get_le(p+26,2));b.count=p[28];x.first=p[29];b.scan_ok=p[30]!=0;
    if(!sample_header_valid(b))return false;
    for(uint8_t i=0;i<count;++i){const auto* q=p+31+i*13;auto& r=b.readings[x.first+i];
        std::copy(q,q+8,r.rom.begin());const auto raw=get_le(q+8,2);
        r.raw16=static_cast<int16_t>(raw<=32767?int32_t(raw):int32_t(raw)-65536);
        r.quality=q[10];r.read_delta=uint16_t(get_le(q+11,2));if(!reading_valid(b,r))return false;
    }
    out=x;return true;
}
enum class AssemblyResult {partial,complete,duplicate,conflict,busy,invalid};
// One in-flight batch per sender IEEE; caller must keep a separate instance
// per peer and reset only after durable acceptance or an explicit recorded gap.
class SampleAssembly {
public:
    AssemblyResult ingest(const SamplePart& p){
        const auto& b=p.batch;
        if(!sample_header_valid(b)||!valid_first(b.count,p.first))return AssemblyResult::invalid;
        const auto n=part_count(b.count,p.first);
        for(uint8_t i=0;i<n;++i)if(!reading_valid(b,b.readings[p.first+i]))return AssemblyResult::invalid;
        if(mask_&&(b.boot!=batch_.boot||b.seq!=batch_.seq))return AssemblyResult::busy;
        if(mask_&&(b.attempt_ms!=batch_.attempt_ms||b.conversion_delta!=batch_.conversion_delta||b.count!=batch_.count||b.scan_ok!=batch_.scan_ok))return AssemblyResult::conflict;
        const uint8_t bit=p.first==0?1:2;
        if(mask_&bit){for(uint8_t i=0;i<n;++i)if(!same_reading(batch_.readings[p.first+i],b.readings[p.first+i]))return AssemblyResult::conflict;return AssemblyResult::duplicate;}
        auto candidate=mask_?batch_:b;
        for(uint8_t i=0;i<n;++i)candidate.readings[p.first+i]=b.readings[p.first+i];
        const uint8_t next=mask_|bit;const bool done=next==(b.count==3?3:1);
        if(done&&!batch_valid(candidate))return AssemblyResult::conflict;
        batch_=candidate;mask_=next;return done?AssemblyResult::complete:AssemblyResult::partial;
    }
    const SampleBatch* complete()const{return mask_&&mask_==(batch_.count==3?3:1)?&batch_:nullptr;}
    void reset(){mask_=0;batch_={};}
private:SampleBatch batch_{};uint8_t mask_=0;
};
struct WireAmbient {uint64_t boot=0,ms=0;int16_t temp_tenths=0;uint16_t rh_tenths=0;uint8_t quality=1;};
using AmbientFrame=std::array<uint8_t,27>;
inline bool valid_ambient(const WireAmbient& a){return a.boot&&a.quality<=3&&(a.quality==0?a.temp_tenths>=0&&a.temp_tenths<=500&&a.rh_tenths<=1000:a.temp_tenths==0&&a.rh_tenths==0);}
inline bool encode_ambient(const WireAmbient& a,AmbientFrame& out){
    if(!valid_ambient(a))return false;
    AmbientFrame f{};f[0]=wire_version;f[1]=ambient_command;put_le(f.data()+2,a.boot,8);put_le(f.data()+10,a.ms,8);put_le(f.data()+18,uint16_t(a.temp_tenths),2);put_le(f.data()+20,a.rh_tenths,2);f[22]=a.quality;put_le(f.data()+23,wire_crc(f.data(),23),4);out=f;return true;
}
inline bool decode_ambient(const uint8_t* p,size_t n,WireAmbient& out){
    if(!p||n!=27||p[0]!=wire_version||p[1]!=ambient_command||get_le(p+23,4)!=wire_crc(p,23))return false;
    const auto raw=get_le(p+18,2);WireAmbient a{get_le(p+2,8),get_le(p+10,8),static_cast<int16_t>(raw<=32767?int32_t(raw):int32_t(raw)-65536),uint16_t(get_le(p+20,2)),p[22]};
    if(!valid_ambient(a))return false;
    out=a;return true;
}
}
