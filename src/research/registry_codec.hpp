#pragma once
#include "sensor_registry.hpp"
#include <array>
#include <cstring>
#include <memory>
#include <new>
namespace ciq {
// Versioned binary format, independent of compiler struct packing.
// Header: magic[4], version u8, count u8, revision u32 LE.
// Record: ROM[8], role u8, flags u8, signed offset milli-C i16 LE,
// interval u32 LE, name[32], location[32]. Trailer: CRC32 LE.
constexpr size_t config_header=10,config_record=80,config_trailer=4;
constexpr size_t config_max=config_header+registry_capacity*config_record+config_trailer;
using ConfigBytes=std::array<uint8_t,config_max>;
inline void put32(uint8_t* p,uint32_t v) {for(unsigned i=0;i<4;++i)p[i]=uint8_t(v>>(8*i));}
inline uint32_t get32(const uint8_t* p) {uint32_t v=0;for(unsigned i=0;i<4;++i)v|=uint32_t(p[i])<<(8*i);return v;}
inline uint32_t config_crc(const uint8_t* p,size_t n) {
    uint32_t c=0xffffffffu;
    for(size_t i=0;i<n;++i) {c^=p[i];for(int b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}
    return c^0xffffffffu;
}
inline size_t encode_config(const SensorRegistry& reg,uint32_t rev,ConfigBytes& out) {
    out.fill(0);std::memcpy(out.data(),"CIQR",4);out[4]=1;out[5]=uint8_t(reg.count());put32(out.data()+6,rev);
    for(size_t i=0;i<reg.count();++i) {
        const auto& s=*reg.at(i);auto* p=out.data()+config_header+i*config_record;
        std::memcpy(p,s.rom.data(),8);p[8]=uint8_t(s.role);p[9]=uint8_t((s.enabled?1:0)|(s.logging?2:0));
        const auto off=static_cast<uint16_t>(static_cast<int16_t>(std::lround(s.offset_c*1000)));
        p[10]=uint8_t(off);p[11]=uint8_t(off>>8);put32(p+12,s.interval_ms);
        std::memcpy(p+16,s.name.data(),32);std::memcpy(p+48,s.location.data(),32);
    }
    const size_t end=config_header+reg.count()*config_record;
    put32(out.data()+end,config_crc(out.data(),end));return end+config_trailer;
}
inline bool decode_config(const uint8_t* p,size_t n,SensorRegistry& reg,uint32_t& rev) {
    if(!p||n<config_header+config_trailer||n>config_max||std::memcmp(p,"CIQR",4)||p[4]!=1||p[5]>registry_capacity) return false;
    const size_t end=config_header+size_t(p[5])*config_record;
    if(n!=end+config_trailer||get32(p+end)!=config_crc(p,end))return false;
    std::unique_ptr<SensorRegistry> next(new(std::nothrow) SensorRegistry);
    if(!next)return false;
    for(size_t i=0;i<p[5];++i) {
        const auto* r=p+config_header+i*config_record;
        Rom rom{};std::memcpy(rom.data(),r,8);
        if(r[9]&~3u||!std::memchr(r+16,0,32)||!std::memchr(r+48,0,32))return false;
        const int32_t bits=int32_t(r[10])+(int32_t(r[11])<<8);
        const int32_t signed_off=bits>=32768?bits-65536:bits;
        if(!next->restore(rom,static_cast<Role>(r[8]),r[9]&1,r[9]&2,signed_off/1000.0,get32(r+12),
             reinterpret_cast<const char*>(r+16),reinterpret_cast<const char*>(r+48)))return false;
    }
    reg=*next;rev=get32(p+6);return true;
}
}
