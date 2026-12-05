#include "registry_codec.hpp"
#include <cassert>
#include <cmath>
using namespace ciq;
static Rom rom(unsigned n) {
    Rom r{{0x28,static_cast<uint8_t>(n),0,0,0,0,0,0}};
    for(unsigned c=0;c<256;++c){r[7]=static_cast<uint8_t>(c);if(valid_rom(r))return r;}
    assert(false);return {};
}
int main(){
    SensorRegistry a,b;
    Rom ids[32];for(unsigned i=0;i<32;++i)ids[i]=rom(i);
    assert(a.discover(ids,32));
    assert(a.assign(ids[0],Role::hot_outlet));
    assert(a.label(ids[0],"Cylinder outlet","Airing cupboard"));
    assert(a.configure(ids[0],true,false,-0.125,1000));
    assert(a.record(ids[0],57.5,1000,true));
    ConfigBytes buf{};
    auto n=encode_config(a,17,buf);
    assert(n==config_max);
    uint32_t rev=0;
    assert(decode_config(buf.data(),n,b,rev)&&rev==17&&b.count()==32);
    const auto* s=b.assigned(Role::hot_outlet);
    assert(s&&s->rom==ids[0]&&!s->present&&!s->has_sample&&!s->logging);
    assert(std::fabs(s->offset_c+0.125)<1e-9);
    assert(std::strcmp(s->name.data(),"Cylinder outlet")==0);
    assert(std::strcmp(s->location.data(),"Airing cupboard")==0);
    assert(b.discover(ids,32));
    assert(b.find(ids[0])->present&&!b.find(ids[0])->has_sample);
    buf[30]^=1;assert(!decode_config(buf.data(),n,b,rev)&&rev==17&&b.count()==32);
    buf[30]^=1;assert(!decode_config(buf.data(),n-1,b,rev));
    assert(b.discover(ids+1,31));
    assert(!b.forget(ids[0]));
    assert(b.assign(ids[0],Role::unassigned)&&b.forget(ids[0]));
    auto replacement=rom(32);assert(b.discover(&replacement,1));
    assert(b.assign(replacement,Role::hot_outlet));
}
