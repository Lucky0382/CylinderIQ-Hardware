#pragma once
#include "sample_wire.hpp"
#include "device_inventory.hpp"
#include <cstring>
namespace ciq {
struct TapRaw {
    Ieee ieee{};
    uint64_t c6_boot=0,c6_rx_ms=0,forward_seq=0,queue_drops=0,gaps=0,abandoned=0;
    uint8_t kind=0;
    tapiq::SampleBatch sample{};
    tapiq::WireAmbient ambient{};
};
struct TapRawFrame {std::array<uint8_t,173> bytes{};size_t size=0;};
inline bool encode_tap_raw(const TapRaw& r,TapRawFrame& out){
    if(!valid_ieee(r.ieee)||!r.c6_boot||!r.forward_seq)return false;
    TapRawFrame f;auto* p=f.bytes.data();p[0]=1;p[1]=r.kind;
    std::copy(r.ieee.begin(),r.ieee.end(),p+2);
    tapiq::put_le(p+10,r.c6_boot,8);tapiq::put_le(p+18,r.c6_rx_ms,8);
    tapiq::put_le(p+26,r.forward_seq,8);tapiq::put_le(p+34,r.queue_drops,8);
    tapiq::put_le(p+42,r.gaps,8);tapiq::put_le(p+50,r.abandoned,8);
    size_t end=60;
    if(r.kind==1){
        tapiq::SampleFrame a,b;if(!tapiq::encode_sample(r.sample,0,a))return false;
        p[58]=uint8_t(a.size);std::copy_n(a.bytes.begin(),a.size,p+end);end+=a.size;
        if(r.sample.count==3){
            if(!tapiq::encode_sample(r.sample,2,b))return false;
            p[59]=uint8_t(b.size);std::copy_n(b.bytes.begin(),b.size,p+end);end+=b.size;
        }
    }else if(r.kind==3){
        tapiq::AmbientFrame a;if(!tapiq::encode_ambient(r.ambient,a))return false;
        p[58]=uint8_t(a.size());std::copy(a.begin(),a.end(),p+end);end+=a.size();
    }else return false;
    tapiq::put_le(p+end,tapiq::wire_crc(p,end),4);f.size=end+4;out=f;return true;
}
inline bool decode_tap_raw(const uint8_t* p,size_t n,TapRaw& out){
    if(!p||n<64||n>173||p[0]!=1||size_t(64)+p[58]+p[59]!=n||tapiq::get_le(p+n-4,4)!=tapiq::wire_crc(p,n-4))return false;
    TapRaw r;std::copy_n(p+2,8,r.ieee.begin());
    r.kind=p[1];r.c6_boot=tapiq::get_le(p+10,8);r.c6_rx_ms=tapiq::get_le(p+18,8);
    r.forward_seq=tapiq::get_le(p+26,8);r.queue_drops=tapiq::get_le(p+34,8);
    r.gaps=tapiq::get_le(p+42,8);r.abandoned=tapiq::get_le(p+50,8);
    if(!valid_ieee(r.ieee)||!r.c6_boot||!r.forward_seq)return false;
    if(r.kind==1){
        tapiq::SamplePart a,b;tapiq::SampleAssembly assembly;
        if(!tapiq::decode_sample(p+60,p[58],a)||a.first!=0)return false;
        auto result=assembly.ingest(a);
        if(p[59]){
            if(result!=tapiq::AssemblyResult::partial||!tapiq::decode_sample(p+60+p[58],p[59],b)||b.first!=2)return false;
            result=assembly.ingest(b);
        }
        if(result!=tapiq::AssemblyResult::complete||!assembly.complete())return false;
        r.sample=*assembly.complete();
    }else if(r.kind==3){
        if(p[59]||!tapiq::decode_ambient(p+60,p[58],r.ambient))return false;
    }else return false;
    out=r;return true;
}
inline bool raw_hex(const TapRaw& r,char (&out)[347]){
    TapRawFrame f;if(!encode_tap_raw(r,f))return false;
    constexpr char digits[]="0123456789abcdef";
    for(size_t i=0;i<f.size;++i){out[2*i]=digits[f.bytes[i]>>4];out[2*i+1]=digits[f.bytes[i]&15];}
    out[f.size*2]=0;return true;
}
inline bool parse_raw_hex(const char* s,TapRaw& r){
    if(!s)return false;
    const auto n=std::strlen(s);if(n<128||n>346||n%2)return false;
    auto nib=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    std::array<uint8_t,173> b{};
    for(size_t i=0;i<n/2;++i){const int a=nib(s[2*i]),d=nib(s[2*i+1]);if(a<0||d<0)return false;b[i]=uint8_t(a*16+d);}
    return decode_tap_raw(b.data(),n/2,r);
}
// Link sequence covers every completed batch/ambient enqueue attempt.
struct RawLinkCursor {
    uint64_t boot=0,last=0,missing=0,duplicates=0,boot_changes=0;
    bool accept(const TapRaw& r){
        if(!r.c6_boot||!r.forward_seq||r.c6_boot<boot){++duplicates;return false;}
        if(r.c6_boot!=boot){if(boot)++boot_changes;boot=r.c6_boot;last=0;}
        if(r.forward_seq<=last){++duplicates;return false;}
        const auto gap=r.forward_seq-last-1;missing=gap>UINT64_MAX-missing?UINT64_MAX:missing+gap;
        last=r.forward_seq;return true;
    }
};
}
