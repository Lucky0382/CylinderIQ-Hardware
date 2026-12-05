#include "tap_raw_wire.hpp"
#include <cassert>
using namespace ciq;
int main(){
    TapRaw r;r.ieee={1,2,3,4,5,6,7,8};r.c6_boot=3;r.c6_rx_ms=1000;r.forward_seq=1;r.kind=1;
    r.sample.boot=2;r.sample.seq=8;r.sample.attempt_ms=100;r.sample.count=3;r.sample.conversion_delta=750;r.sample.scan_ok=true;
    for(unsigned i=0;i<3;++i){
        auto& a=r.sample.readings[i];a.rom={0x28,uint8_t(i),2,3,4,5,6,0};
        for(unsigned c=0;c<256;++c){a.rom[7]=uint8_t(c);if(tapiq::wire_rom_valid(a.rom))break;}
        a.raw16=int16_t(320+i);a.quality=0;a.read_delta=760;
    }
    TapRawFrame f;assert(encode_tap_raw(r,f)&&f.size==173);
    TapRaw d;assert(decode_tap_raw(f.bytes.data(),f.size,d)&&d.sample.count==3&&d.sample.readings[2].raw16==322);
    f.bytes[20]^=1;assert(!decode_tap_raw(f.bytes.data(),f.size,d));
    char h[347];assert(raw_hex(r,h)&&parse_raw_hex(h,d)&&d.sample.seq==8);
    r.kind=3;r.ambient={2,1000,210,600,0};assert(raw_hex(r,h)&&parse_raw_hex(h,d)&&d.ambient.rh_tenths==600);
    h[3]='z';assert(!parse_raw_hex(h,d));
    RawLinkCursor c;assert(c.accept(r)&&!c.accept(r));r.forward_seq=4;assert(c.accept(r)&&c.missing==2);
    r.c6_boot=4;r.forward_seq=1;assert(c.accept(r)&&c.boot_changes==1);
    r.c6_boot=3;assert(!c.accept(r));
}
