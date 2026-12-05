#pragma once
#include "../../src_c6/research/tapiq_wire.hpp"
#include "../../src_c6/research/device_inventory.hpp"
#include <array>
#include <cstring>
namespace ciq {
struct TapEventRecord {Ieee ieee{};tapiq::WireEvent event{};};
using TapEventBytes=std::array<uint8_t,51>;
inline bool same_event(const TapEventRecord& a,const TapEventRecord& b){
    return a.ieee==b.ieee&&a.event.key==b.event.key&&a.event.edge_ms==b.event.edge_ms&&a.event.kind==b.event.kind;
}
inline TapEventBytes encode_tap_record(const TapEventRecord& r){
    TapEventBytes out{};const auto event=tapiq::encode_event(r.event);
    std::memcpy(out.data(),r.ieee.data(),8);std::memcpy(out.data()+8,event.data(),event.size());
    tapiq::put_le(out.data()+47,tapiq::wire_crc(out.data(),47),4);return out;
}
inline bool decode_tap_record(const uint8_t* p,size_t n,TapEventRecord& r){
    if(!p||n!=51||tapiq::get_le(p+47,4)!=tapiq::wire_crc(p,47))return false;
    TapEventRecord decoded{};std::memcpy(decoded.ieee.data(),p,8);
    if(!valid_ieee(decoded.ieee)||!tapiq::decode_event(p+8,39,decoded.event))return false;
    r=decoded;return true;
}
inline void tap_record_hex(const TapEventRecord& r,char (&out)[103]){
    const auto bytes=encode_tap_record(r);constexpr char digits[]="0123456789abcdef";
    for(size_t i=0;i<bytes.size();++i){out[2*i]=digits[bytes[i]>>4];out[2*i+1]=digits[bytes[i]&15];}
    out[102]=0;
}
inline bool parse_tap_record(const char* text,TapEventRecord& r){
    if(!text||std::strlen(text)!=102)return false;
    auto nibble=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    TapEventBytes b{};
    for(size_t i=0;i<b.size();++i){int hi=nibble(text[2*i]),lo=nibble(text[2*i+1]);if(hi<0||lo<0)return false;b[i]=uint8_t(hi*16+lo);}
    return decode_tap_record(b.data(),b.size(),r);
}
enum class TapAccept {fresh,duplicate,conflict,invalid,missing_parent,full};
class TapEventLedger {
public:
    static constexpr size_t capacity=4096;
    size_t count()const{return count_;}
    const TapEventRecord* at(size_t i)const{return i<count_?&records_[i]:nullptr;}
    TapAccept check(const TapEventRecord& r)const{
        if(!valid_ieee(r.ieee)||!tapiq::valid_event(r.event))return TapAccept::invalid;
        const auto& k=r.event.key;const TapEventRecord* previous=nullptr;
        for(size_t i=0;i<count_;++i){
            const auto& p=records_[i];const auto& pk=p.event.key;
            if(p.ieee!=r.ieee||pk.boot!=k.boot||pk.id!=k.id)continue;
            if(pk.revision==k.revision)return same_event(p,r)?TapAccept::duplicate:TapAccept::conflict;
            if(pk.revision+1==k.revision)previous=&p;
        }
        if(k.revision>1){
            if(!previous)return TapAccept::missing_parent;
            if(r.event.edge_ms<previous->event.edge_ms||
                (k.revision==3&&previous->event.kind!=2))return TapAccept::invalid;
        }
        return count_==capacity?TapAccept::full:TapAccept::fresh;
    }
    // Only called after a successful durable commit or verified storage recovery.
    bool append_committed(const TapEventRecord& r){
        if(check(r)!=TapAccept::fresh)return false;
        records_[count_++]=r;return true;
    }
private:
    std::array<TapEventRecord,capacity> records_{};size_t count_=0;
};
}
