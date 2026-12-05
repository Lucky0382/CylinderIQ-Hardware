#pragma once
#include "device_inventory.hpp"
#include <cstring>
namespace ciq {
constexpr uint16_t zcl_onoff=0x0006,zcl_electrical=0x0b04,zcl_meter=0x0702,zcl_basic=0;
struct MeterValue {
    bool known=false;
    int64_t raw=0;
    uint64_t ms=0;
    bool fresh(uint64_t now,uint64_t max_age)const{return known&&now>=ms&&now-ms<=max_age;}
    void set(int64_t v,uint64_t t){raw=v;ms=t;known=true;}
};
struct MeterState {
    MeterValue relay,volts,amps,watts,wh;
    Scale voltage_scale,current_scale,power_scale,energy_scale;
    bool unit_known=false,kwh=false;
    char manufacturer[33]{},model[33]{};
    bool moes()const{return std::strcmp(manufacturer,"_TZ3000_jsfzkftc")==0&&std::strcmp(model,"TS0001")==0;}
    double voltage_v(uint64_t now)const{return volts.fresh(now,120000)?voltage(static_cast<uint16_t>(volts.raw),voltage_scale):NAN;}
    double current_a(uint64_t now)const{return amps.fresh(now,20000)?current(static_cast<uint16_t>(amps.raw),current_scale):NAN;}
    double power_w(uint64_t now)const{return watts.fresh(now,20000)?power(static_cast<int16_t>(watts.raw),power_scale):NAN;}
    double energy_kwh(uint64_t now)const{return unit_known&&kwh&&wh.fresh(now,120000)?energy(static_cast<uint64_t>(wh.raw),energy_scale):NAN;}
};
inline uint64_t read_le(const uint8_t* p,size_t n){uint64_t r=0;for(size_t i=0;i<n;++i)r|=uint64_t(p[i])<<(8*i);return r;}
inline bool set_scale(uint32_t& target,MeterValue& raw,uint32_t value){
    if(target&&target!=value)raw.known=false;
    target=value;return true;
}
inline bool meter_attribute(MeterState& s,uint16_t cluster,uint16_t id,uint8_t type,const void* data,size_t size,uint64_t ms){
    if(!data)return false;
    const auto* p=static_cast<const uint8_t*>(data);
    if(cluster==zcl_basic&&(id==4||id==5)&&type==0x42&&size>=1&&p[0]<=32&&size>=size_t(p[0])+1){
        char* dest=id==4?s.manufacturer:s.model;
        std::memset(dest,0,33);std::memcpy(dest,p+1,p[0]);return true;
    }
    if(cluster==zcl_onoff&&id==0&&type==0x10&&size==1){
        if(*p>1){s.relay.known=false;return false;}
        s.relay.set(*p,ms);return true;
    }
    if(cluster==zcl_electrical&&size==2){
        const auto v=static_cast<uint16_t>(read_le(p,2));
        if(type==0x21){
            switch(id){
                case 0x0505: if(v==0xffff){s.volts.known=false;return false;}s.volts.set(v,ms);return true;
                case 0x0508: if(v==0xffff){s.amps.known=false;return false;}s.amps.set(v,ms);return true;
                case 0x0600:return set_scale(s.voltage_scale.multiplier,s.volts,v==0xffff?0:v);
                case 0x0601:return set_scale(s.voltage_scale.divisor,s.volts,v==0xffff?0:v);
                case 0x0602:return set_scale(s.current_scale.multiplier,s.amps,v==0xffff?0:v);
                case 0x0603:return set_scale(s.current_scale.divisor,s.amps,v==0xffff?0:v);
                case 0x0604:return set_scale(s.power_scale.multiplier,s.watts,v==0xffff?0:v);
                case 0x0605:return set_scale(s.power_scale.divisor,s.watts,v==0xffff?0:v);
            }
        }
        if(id==0x050b&&type==0x29){
            if(v==0x8000){s.watts.known=false;return false;}
            s.watts.set(v<=0x7fff?int64_t(v):int64_t(v)-65536,ms);return true;
        }
    }
    if(cluster==zcl_meter){
        if(id==0&&type==0x25&&size==6){
            const auto v=read_le(p,6);if(v==0xffffffffffffULL){s.wh.known=false;return false;}
            s.wh.set(static_cast<int64_t>(v),ms);return true;
        }
        if((id==0x0301||id==0x0302)&&type==0x22&&size==3){
            const auto v=static_cast<uint32_t>(read_le(p,3));
            return set_scale(id==0x0301?s.energy_scale.multiplier:s.energy_scale.divisor,s.wh,v==0xffffff?0:v);
        }
        if(id==0x0300&&type==0x30&&size==1){
            if(s.unit_known&&s.kwh!=(*p==0))s.wh.known=false;
            s.unit_known=*p!=0xff;s.kwh=*p==0;return true;
        }
    }
    return false;
}
}
