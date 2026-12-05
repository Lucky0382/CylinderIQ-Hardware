#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace ciq {
constexpr uint64_t commissioning_hold_ms=3000;
constexpr uint64_t commissioning_window_ms=300000;
constexpr size_t commissioning_token_chars=32;
class CommissioningGesture {
public:
    // Requires a stable released button after boot, then a deliberate hold.
    bool update(bool pressed,uint64_t now) {
        if(seen_&&now<last_) {*this=CommissioningGesture{};return false;}
        last_=now;
        if(!seen_||pressed!=raw_) {seen_=true;raw_=pressed;since_=now;}
        if(now-since_<50)return false;
        if(!raw_) {armed_=true;fired_=false;return false;}
        if(armed_&&!fired_&&now-since_>=commissioning_hold_ms) {
            fired_=true;return true;
        }
        return false;
    }
private:
    bool seen_=false,raw_=false,armed_=false,fired_=false;
    uint64_t since_=0,last_=0;
};

class CommissioningGate {
public:
    void open(const char* token,uint64_t now) {
        close();
        if(!token||std::strlen(token)!=commissioning_token_chars)return;
        std::memcpy(token_,token,commissioning_token_chars);
        opened_=now;active_=true;
    }
    void close() {
        std::memset(token_,0,sizeof(token_));active_=false;opened_=0;
    }
    bool active(uint64_t now) const {
        return active_&&now>=opened_&&now-opened_<commissioning_window_ms;
    }
    bool authorize(const char* token,uint64_t now) const {
        if(!active(now)||!token||std::strlen(token)!=commissioning_token_chars)return false;
        unsigned diff=0;
        for(size_t i=0;i<commissioning_token_chars;++i)
            diff|=static_cast<unsigned char>(token_[i])^static_cast<unsigned char>(token[i]);
        return diff==0;
    }
private:
    char token_[commissioning_token_chars+1]{};
    uint64_t opened_=0;
    bool active_=false;
};
}
