#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
namespace iqclock {
constexpr uint8_t request_cmd=6,response_cmd=7;
using Request=std::array<uint8_t,13>;
using Reply=std::array<uint8_t,37>;
struct Response {uint64_t nonce=0,boot=0,rx_ms=0,tx_ms=0;};
inline void put(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(8*i));}
inline uint64_t get(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(8*i);return v;}
inline uint32_t crc(const uint8_t* p,size_t n){uint32_t c=0xffffffffu;for(size_t i=0;i<n;++i){c^=p[i];for(unsigned b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}return c^0xffffffffu;}
inline Request request(uint64_t nonce){Request b{};b[0]=1;put(b.data()+1,nonce,8);put(b.data()+9,crc(b.data(),9),4);return b;}
inline bool decode_request(const uint8_t* p,size_t n,uint64_t& nonce){
    if(!p||n!=13||p[0]!=1||get(p+9,4)!=crc(p,9)||!get(p+1,8))return false;
    nonce=get(p+1,8);return true;
}
inline Reply response(const Response& r){Reply b{};b[0]=1;put(b.data()+1,r.nonce,8);put(b.data()+9,r.boot,8);put(b.data()+17,r.rx_ms,8);put(b.data()+25,r.tx_ms,8);put(b.data()+33,crc(b.data(),33),4);return b;}
inline bool decode_response(const uint8_t* p,size_t n,Response& r){
    if(!p||n!=37||p[0]!=1||get(p+33,4)!=crc(p,33))return false;
    const Response v{get(p+1,8),get(p+9,8),get(p+17,8),get(p+25,8)};
    if(!v.nonce||!v.boot||v.tx_ms<v.rx_ms)return false;
    r=v;return true;
}
}
