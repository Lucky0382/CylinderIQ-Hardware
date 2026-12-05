#pragma once
#include "metering.hpp"
#include "tapiq_wire.hpp"
#include <algorithm>
namespace ciq {
enum class MeterRole:uint8_t {unassigned,upper,lower,unknown};
enum class MeterOrigin:uint8_t {report=1,read_response=2};
// Exact attribute payload in ZCL byte order; no scaled floating point on wire.
struct MeterRecord {
    Ieee ieee{};uint64_t boot=0,seq=0,rx_ms=0;
    uint32_t queue_drops=0,role_revision=0;
    uint16_t cluster=0,attribute=0;
    uint8_t type=0,width=0,origin=0,role=0,flags=0;
    std::array<uint8_t,6> raw{};
    Scale scale{};
};
constexpr uint8_t meter_accepted=1,meter_unit_known=2,meter_unit_kwh=4;
inline bool meter_schema(uint16_t cluster,uint16_t id,uint8_t type,size_t width){
    if(cluster==zcl_onoff)return id==0&&type==0x10&&width==1;
    if(cluster==zcl_electrical&&width==2){
        if(id==0x050b)return type==0x29;
        return type==0x21&&(id==0x0505||id==0x0508||(id>=0x0600&&id<=0x0605));
    }
    if(cluster==zcl_meter){
        if(id==0)return type==0x25&&width==6;
        if(id==0x0300)return type==0x30&&width==1;
        return (id==0x0301||id==0x0302)&&type==0x22&&width==3;
    }
    return false;
}
inline Scale meter_record_scale(const MeterState& s,uint16_t cluster,uint16_t id){
    if(cluster==zcl_electrical){
        if(id==0x0505||id==0x0600||id==0x0601)return s.voltage_scale;
        if(id==0x0508||id==0x0602||id==0x0603)return s.current_scale;
        if(id==0x050b||id==0x0604||id==0x0605)return s.power_scale;
    }
    if(cluster==zcl_meter)return s.energy_scale;
    return {};
}
inline bool meter_record_valid(const MeterRecord& r){
    if(!valid_ieee(r.ieee)||!r.boot||!r.seq||r.origin<1||r.origin>2||r.role>3||(r.flags&~7u)||
       ((r.flags&meter_unit_kwh)&&!(r.flags&meter_unit_known))||!meter_schema(r.cluster,r.attribute,r.type,r.width))return false;
    for(size_t i=r.width;i<r.raw.size();++i)if(r.raw[i])return false;
    return true;
}
using MeterBytes=std::array<uint8_t,68>;
inline bool encode_meter_record(const MeterRecord& r,MeterBytes& out){
    if(!meter_record_valid(r))return false;
    MeterBytes b{};auto* p=b.data();p[0]=1;p[1]=r.origin;p[2]=r.role;p[3]=r.flags;
    std::copy(r.ieee.begin(),r.ieee.end(),p+4);
    tapiq::put_le(p+12,r.boot,8);tapiq::put_le(p+20,r.seq,8);tapiq::put_le(p+28,r.rx_ms,8);
    tapiq::put_le(p+36,r.queue_drops,4);tapiq::put_le(p+40,r.role_revision,4);
    tapiq::put_le(p+44,r.cluster,2);tapiq::put_le(p+46,r.attribute,2);p[48]=r.type;p[49]=r.width;
    std::copy(r.raw.begin(),r.raw.end(),p+50);tapiq::put_le(p+56,r.scale.multiplier,4);tapiq::put_le(p+60,r.scale.divisor,4);
    tapiq::put_le(p+64,tapiq::wire_crc(p,64),4);out=b;return true;
}
inline bool decode_meter_record(const uint8_t* p,size_t n,MeterRecord& out){
    if(!p||n!=68||p[0]!=1||tapiq::get_le(p+64,4)!=tapiq::wire_crc(p,64))return false;
    MeterRecord r;r.origin=p[1];r.role=p[2];r.flags=p[3];std::copy_n(p+4,8,r.ieee.begin());
    r.boot=tapiq::get_le(p+12,8);r.seq=tapiq::get_le(p+20,8);r.rx_ms=tapiq::get_le(p+28,8);
    r.queue_drops=uint32_t(tapiq::get_le(p+36,4));r.role_revision=uint32_t(tapiq::get_le(p+40,4));
    r.cluster=uint16_t(tapiq::get_le(p+44,2));r.attribute=uint16_t(tapiq::get_le(p+46,2));r.type=p[48];r.width=p[49];
    std::copy_n(p+50,6,r.raw.begin());r.scale.multiplier=uint32_t(tapiq::get_le(p+56,4));r.scale.divisor=uint32_t(tapiq::get_le(p+60,4));
    if(!meter_record_valid(r))return false;
    out=r;return true;
}
inline void meter_hex(const MeterBytes& b,char (&out)[137]){
    constexpr char digits[]="0123456789abcdef";
    for(size_t i=0;i<b.size();++i){out[i*2]=digits[b[i]>>4];out[i*2+1]=digits[b[i]&15];}out[136]=0;
}
inline bool parse_meter_hex(const char* s,MeterBytes& b,MeterRecord& r){
    if(!s||std::strlen(s)!=136)return false;
    auto nib=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    for(size_t i=0;i<b.size();++i){const int a=nib(s[i*2]),d=nib(s[i*2+1]);if(a<0||d<0)return false;b[i]=uint8_t(a*16+d);}
    return decode_meter_record(b.data(),b.size(),r);
}
// Delta between two counter observations is a conditional candidate only.
// Caller must establish complete intervening stream and stable mapping/scale.
enum class CounterQuality:uint8_t {unavailable,discontinuity,regression,candidate};
struct CounterDelta {CounterQuality quality=CounterQuality::unavailable;uint64_t raw_delta=0;double kwh=NAN;};
inline bool counter_known(const MeterRecord& r){
    return meter_record_valid(r)&&r.cluster==zcl_meter&&r.attribute==0&&
        (r.flags&7u)==7u&&r.scale.multiplier&&r.scale.divisor&&read_le(r.raw.data(),6)<0xffffffffffffULL;
}
inline CounterDelta meter_counter_delta(const MeterRecord& a,const MeterRecord& b,bool interval_verified){
    CounterDelta out;
    if(!counter_known(a)||!counter_known(b))return out;
    if(!interval_verified||a.ieee!=b.ieee||a.boot!=b.boot||a.role_revision!=b.role_revision||
       a.role!=b.role||a.role==uint8_t(MeterRole::unknown)||a.queue_drops!=b.queue_drops||
       a.scale.multiplier!=b.scale.multiplier||a.scale.divisor!=b.scale.divisor||b.seq<=a.seq||b.rx_ms<=a.rx_ms){
        out.quality=CounterQuality::discontinuity;return out;
    }
    const auto x=read_le(a.raw.data(),6),y=read_le(b.raw.data(),6);
    if(y<x){out.quality=CounterQuality::regression;return out;}
    out.quality=CounterQuality::candidate;out.raw_delta=y-x;out.kwh=scaled(out.raw_delta,a.scale);return out;
}
}
