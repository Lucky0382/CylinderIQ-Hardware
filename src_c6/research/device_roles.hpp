#pragma once
#include "device_inventory.hpp"
#include <cstring>
namespace ciq {
// Only explicit upper/lower MOES assignments. An empty IEEE clears a role.
struct ImmersionRoles {
    uint32_t revision=0;
    Ieee upper{},lower{};
};
inline bool empty_ieee(const Ieee& a){for(auto b:a)if(b)return false;return true;}
inline bool roles_valid(const ImmersionRoles& r){
    return (empty_ieee(r.upper)||valid_ieee(r.upper))&&
           (empty_ieee(r.lower)||valid_ieee(r.lower))&&
           (empty_ieee(r.upper)||r.upper!=r.lower);
}
inline bool next_roles(const ImmersionRoles& current,uint32_t expected,
                       const Ieee& upper,const Ieee& lower,ImmersionRoles& out){
    if(expected!=current.revision||expected==UINT32_MAX)return false;
    ImmersionRoles candidate{expected+1,upper,lower};
    if(!roles_valid(candidate))return false;
    out=candidate;return true;
}
// Fixed-size versioned encoding, no compiler packing dependency.
using RoleBytes=std::array<uint8_t,29>;
inline uint32_t role_crc(const uint8_t* p,size_t n){
    uint32_t c=0xffffffffu;
    for(size_t i=0;i<n;++i){c^=p[i];for(unsigned b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}
    return c^0xffffffffu;
}
inline void role_put32(uint8_t* p,uint32_t v){for(unsigned i=0;i<4;++i)p[i]=uint8_t(v>>(8*i));}
inline uint32_t role_get32(const uint8_t* p){uint32_t v=0;for(unsigned i=0;i<4;++i)v|=uint32_t(p[i])<<(8*i);return v;}
inline RoleBytes encode_roles(const ImmersionRoles& r){
    RoleBytes b{};std::memcpy(b.data(),"CIQZ",4);b[4]=1;role_put32(b.data()+5,r.revision);
    std::memcpy(b.data()+9,r.upper.data(),8);std::memcpy(b.data()+17,r.lower.data(),8);
    role_put32(b.data()+25,role_crc(b.data(),25));return b;
}
inline bool decode_roles(const uint8_t* p,size_t n,ImmersionRoles& out){
    if(!p||n!=29||std::memcmp(p,"CIQZ",4)||p[4]!=1||role_get32(p+25)!=role_crc(p,25))return false;
    ImmersionRoles r{};r.revision=role_get32(p+5);std::memcpy(r.upper.data(),p+9,8);std::memcpy(r.lower.data(),p+17,8);
    if(!roles_valid(r))return false;
    out=r;return true;
}
}
