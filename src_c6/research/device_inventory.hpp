#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <cmath>
namespace ciq {
using Ieee=std::array<uint8_t,8>;
inline bool valid_ieee(const Ieee& a){bool nonzero=false,nonff=false;for(auto b:a){nonzero|=b!=0;nonff|=b!=255;}return nonzero&&nonff;}
struct Device {Ieee ieee{};uint16_t address=0xffff;uint64_t announced_ms=0;bool address_known=false;};
class DeviceInventory {
public:
    size_t count() const{return count_;}
    const Device* at(size_t n)const{return n<count_?&devices_[n]:nullptr;}
    bool announce(const Ieee& id,uint16_t address,uint64_t now){
        if(!valid_ieee(id)||address==0||address>=0xfff8)return false;
        size_t index=count_;
        for(size_t i=0;i<count_;++i)if(devices_[i].ieee==id){index=i;break;}
        if(index==count_&&count_==devices_.size())return false;
        for(size_t i=0;i<count_;++i)if(i!=index&&devices_[i].address_known&&devices_[i].address==address)devices_[i].address_known=false;
        devices_[index]={id,address,now,true};if(index==count_)++count_;return true;
    }
private:
    std::array<Device,32> devices_{};size_t count_=0;
};
struct Scale {uint32_t multiplier=0,divisor=0;};
inline double scaled(uint64_t raw,Scale s){return s.multiplier&&s.divisor?double(raw)*s.multiplier/s.divisor:NAN;}
inline double voltage(uint16_t raw,Scale s){return raw==0xffff?NAN:scaled(raw,s);}
inline double current(uint16_t raw,Scale s){return raw==0xffff?NAN:scaled(raw,s);}
inline double power(int16_t raw,Scale s){return raw==INT16_MIN?NAN:(raw<0?-scaled(uint64_t(-int32_t(raw)),s):scaled(uint64_t(raw),s));}
inline double energy(uint64_t raw,Scale s){return raw>=0xffffffffffffULL?NAN:scaled(raw,s);}
}
