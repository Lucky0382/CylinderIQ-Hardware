#pragma once
#include "outlet_calibration.hpp"
#include <cstring>
#include <memory>
#include <new>
namespace ciq {
constexpr size_t outlet_header=6,outlet_record=84,outlet_trailer=4;
constexpr size_t outlet_blob_max=outlet_header+outlet_trial_capacity*outlet_record+outlet_trailer;
using OutletBytes=std::array<uint8_t,outlet_blob_max>;
inline void outlet_put(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(8*i));}
inline uint64_t outlet_get(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(8*i);return v;}
inline int32_t outlet_signed(const uint8_t* p){const auto u=outlet_get(p,4);return static_cast<int32_t>(u<=INT32_MAX?int64_t(u):int64_t(u)-4294967296LL);}
inline uint32_t outlet_crc(const uint8_t* p,size_t n){
    uint32_t c=0xffffffffu;
    for(size_t i=0;i<n;++i){c^=p[i];for(int b=0;b<8;++b)c=(c>>1)^((c&1)?0xedb88320u:0);}
    return c^0xffffffffu;
}
inline size_t encode_outlets(const OutletLedger& ledger,OutletBytes& out){
    out.fill(0);std::memcpy(out.data(),"CIQO",4);out[4]=1;out[5]=uint8_t(ledger.count());
    for(size_t i=0;i<ledger.count();++i){
        const auto& t=*ledger.at(i);auto* p=out.data()+outlet_header+i*outlet_record;
        std::memcpy(p,t.boot.data(),16);outlet_put(p+16,t.event_id,8);outlet_put(p+24,t.outlet_id,8);
        outlet_put(p+32,t.config_revision,4);p[36]=uint8_t(t.path);p[37]=uint8_t(t.use);
        p[38]=(t.constant_flow?1:0)|(t.isolated_path?2:0)|(t.aligned?4:0);
        outlet_put(p+40,t.start_ms,8);outlet_put(p+48,t.arrival_ms,8);outlet_put(p+56,t.stop_ms,8);
        outlet_put(p+64,t.total_ml,4);outlet_put(p+68,t.threshold_ml,4);
        outlet_put(p+72,uint32_t(t.initial_mc),4);outlet_put(p+76,uint32_t(t.source_mc),4);outlet_put(p+80,uint32_t(t.threshold_mc),4);
    }
    const size_t end=outlet_header+ledger.count()*outlet_record;
    outlet_put(out.data()+end,outlet_crc(out.data(),end),4);return end+outlet_trailer;
}
inline bool decode_outlets(const uint8_t* bytes,size_t n,OutletLedger& ledger){
    if(!bytes||n<outlet_header+outlet_trailer||n>outlet_blob_max||std::memcmp(bytes,"CIQO",4)||bytes[4]!=1||bytes[5]>outlet_trial_capacity)return false;
    const size_t end=outlet_header+bytes[5]*outlet_record;
    if(n!=end+outlet_trailer||outlet_get(bytes+end,4)!=outlet_crc(bytes,end))return false;
    std::unique_ptr<OutletLedger> next(new(std::nothrow) OutletLedger);
    if(!next)return false;
    for(size_t i=0;i<bytes[5];++i){
        const auto* p=bytes+outlet_header+i*outlet_record;
        if((p[38]&~7u)||p[39])return false;
        OutletTrial t;std::memcpy(t.boot.data(),p,16);
        t.event_id=outlet_get(p+16,8);t.outlet_id=outlet_get(p+24,8);t.config_revision=uint32_t(outlet_get(p+32,4));
        t.path=static_cast<OutletPath>(p[36]);t.use=static_cast<TrialUse>(p[37]);
        t.constant_flow=p[38]&1;t.isolated_path=p[38]&2;t.aligned=p[38]&4;
        t.start_ms=outlet_get(p+40,8);t.arrival_ms=outlet_get(p+48,8);t.stop_ms=outlet_get(p+56,8);
        t.total_ml=uint32_t(outlet_get(p+64,4));t.threshold_ml=uint32_t(outlet_get(p+68,4));
        t.initial_mc=outlet_signed(p+72);t.source_mc=outlet_signed(p+76);t.threshold_mc=outlet_signed(p+80);
        if(!next->append(t))return false;
    }
    ledger=*next;return true;
}
}
