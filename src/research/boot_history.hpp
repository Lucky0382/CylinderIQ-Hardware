#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
namespace ciqdiag {
constexpr size_t history_capacity=12;
constexpr size_t header_bytes=16,entry_bytes=16,history_bytes=header_bytes+history_capacity*entry_bytes+4;
struct Boot {uint64_t sequence=0;uint32_t reset_reason=0;uint8_t slot=255;uint8_t state=255;};
struct History {
    uint64_t total=0;
    uint8_t count=0;
    std::array<Boot,history_capacity> entries{};
    bool append(uint32_t reason,uint8_t slot,uint8_t state){
        if(total==UINT64_MAX||count>history_capacity)return false;
        if(count==history_capacity){for(size_t i=1;i<count;++i)entries[i-1]=entries[i];}
        else ++count;
        entries[count-1]={++total,reason,slot,state};return true;
    }
};
using Image=std::array<uint8_t,history_bytes>;
inline void put(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(8*i));}
inline uint64_t get(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(8*i);return v;}
inline uint32_t crc(const uint8_t* p,size_t n){uint32_t c=0xffffffffu;for(size_t i=0;i<n;++i){c^=p[i];for(unsigned b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}return c^0xffffffffu;}
inline bool valid(const History& h){
    if(h.count>history_capacity||h.total<h.count||(h.count==0&&h.total!=0)||
       (h.count<history_capacity&&h.total!=h.count))return false;
    for(size_t i=0;i<h.count;++i)
        if(h.entries[i].sequence!=h.total-h.count+i+1)return false;
    return true;
}
inline bool encode(const History& h,Image& out){
    if(!valid(h))return false;
    Image b{};b[0]='C';b[1]='I';b[2]='Q';b[3]='B';b[4]=1;b[5]=h.count;put(b.data()+8,h.total,8);
    for(size_t i=0;i<h.count;++i){
        const auto& e=h.entries[i];auto* p=b.data()+header_bytes+i*entry_bytes;
        put(p,e.sequence,8);put(p+8,e.reset_reason,4);p[12]=e.slot;p[13]=e.state;
    }
    put(b.data()+b.size()-4,crc(b.data(),b.size()-4),4);out=b;return true;
}
inline bool decode(const uint8_t* p,size_t n,History& out){
    if(!p||n!=history_bytes||p[0]!='C'||p[1]!='I'||p[2]!='Q'||p[3]!='B'||p[4]!=1||
       p[5]>history_capacity||p[6]||p[7]||get(p+n-4,4)!=crc(p,n-4))return false;
    History h;h.count=p[5];h.total=get(p+8,8);
    for(size_t i=0;i<history_capacity;++i){
        const auto* e=p+header_bytes+i*entry_bytes;
        if(i<h.count){
            if(e[14]||e[15])return false;
            h.entries[i]={get(e,8),uint32_t(get(e+8,4)),e[12],e[13]};
        }else for(size_t j=0;j<entry_bytes;++j)if(e[j])return false;
    }
    if(!valid(h))return false;
    out=h;return true;
}
}
