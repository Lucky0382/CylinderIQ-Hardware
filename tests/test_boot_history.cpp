#include "boot_history.hpp"
#include <cassert>
using namespace ciqdiag;
int main(){
    History h,decoded;Image b;
    assert(encode(h,b)&&decode(b.data(),b.size(),decoded)&&decoded.total==0);
    for(unsigned i=0;i<50;++i)assert(h.append(i,1,2));
    assert(h.count==12&&h.total==50&&h.entries[0].sequence==39&&h.entries[11].reset_reason==49);
    assert(encode(h,b)&&decode(b.data(),b.size(),decoded)&&decoded.total==50);
    b[20]^=1;assert(!decode(b.data(),b.size(),decoded)&&decoded.total==50);
    assert(encode(h,b));b[16+14]=1;put(b.data()+b.size()-4,crc(b.data(),b.size()-4),4);
    assert(!decode(b.data(),b.size(),decoded));
    assert(!decode(b.data(),b.size()-1,decoded));
    h.entries[0].sequence=2;assert(!encode(h,b));
    History end;end.total=UINT64_MAX;end.count=12;assert(!end.append(1,0,0));
}
