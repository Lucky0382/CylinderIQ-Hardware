#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
namespace tapiq {
constexpr uint8_t wire_version=1;
enum class WireType:uint8_t {event=2,ack=5};
struct EventKey {uint64_t boot=0,id=0,revision=0;};
inline bool operator==(const EventKey& a,const EventKey& b){return a.boot==b.boot&&a.id==b.id&&a.revision==b.revision;}
struct WireEvent {EventKey key{};uint64_t edge_ms=0;uint8_t kind=0;};
inline bool valid_key(const EventKey& k){return k.boot&&k.id&&k.revision>=1&&k.revision<=3;}
inline bool valid_event(const WireEvent& e){return valid_key(e.key)&&((e.kind==1&&e.key.revision==1)||((e.kind==2||e.kind==3||e.kind==5)&&e.key.revision==2)||(e.kind==4&&e.key.revision==3));}
inline void put_le(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(8*i));}
inline uint64_t get_le(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(8*i);return v;}
inline uint32_t wire_crc(const uint8_t* p,size_t n){uint32_t c=0xffffffffu;for(size_t i=0;i<n;++i){c^=p[i];for(unsigned b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}return c^0xffffffffu;}
inline void put_key(uint8_t* p,const EventKey& k){put_le(p,k.boot,8);put_le(p+8,k.id,8);put_le(p+16,k.revision,8);}
inline EventKey get_key(const uint8_t* p){return {get_le(p,8),get_le(p+8,8),get_le(p+16,8)};}
using EventFrame=std::array<uint8_t,39>;
using AckFrame=std::array<uint8_t,30>;
inline EventFrame encode_event(const WireEvent& e){EventFrame b{};b[0]=wire_version;b[1]=uint8_t(WireType::event);put_key(b.data()+2,e.key);put_le(b.data()+26,e.edge_ms,8);b[34]=e.kind;put_le(b.data()+35,wire_crc(b.data(),35),4);return b;}
inline bool decode_event(const uint8_t* p,size_t n,WireEvent& out){if(!p||n!=39||p[0]!=wire_version||p[1]!=uint8_t(WireType::event)||get_le(p+35,4)!=wire_crc(p,35))return false;WireEvent e{get_key(p+2),get_le(p+26,8),p[34]};if(!valid_event(e))return false;out=e;return true;}
inline AckFrame encode_ack(const EventKey& k){AckFrame b{};b[0]=wire_version;b[1]=uint8_t(WireType::ack);put_key(b.data()+2,k);put_le(b.data()+26,wire_crc(b.data(),26),4);return b;}
inline bool decode_ack(const uint8_t* p,size_t n,EventKey& out){if(!p||n!=30||p[0]!=wire_version||p[1]!=uint8_t(WireType::ack)||get_le(p+26,4)!=wire_crc(p,26))return false;auto k=get_key(p+2);if(!valid_key(k))return false;out=k;return true;}
}
