#include "tapota_wire.hpp"
#include <cassert>
using namespace tapota;
int main(){
    Message m;m.op=Op::data;m.request=7;m.session=42;m.size=max_data;m.data[37]=255;
    Frame f;Message x;assert(encode(m,f)&&f.size==61&&decode(f.bytes.data(),f.size,x)&&x.data==m.data);
    auto bad=f;bad.bytes[20]^=1;assert(!decode(bad.bytes.data(),bad.size,x));
    assert(!decode(f.bytes.data(),f.size-1,x));
    Cursor c;c.reset(39);assert(c.commit(m)&&c.next()==38);assert(c.check(m)==Cursor::Result::duplicate);
    m.data[0]=1;assert(c.check(m)==Cursor::Result::reject);
    m.offset=39;m.size=1;assert(c.check(m)==Cursor::Result::reject);
    m.offset=38;assert(c.commit(m)&&c.complete());
    m.session=0;assert(!encode(m,f));
    m.session=42;m.op=Op::manifest;m.offset=256;m.size=32;assert(encode(m,f)&&decode(f.bytes.data(),f.size,x));
    m.size=31;assert(!encode(m,f));
    m.op=Op::status;m.offset=0;m.size=0;assert(encode(m,f)&&decode(f.bytes.data(),f.size,x));
    m.response=true;m.size=38;m.data[0]=0;assert(encode(m,f)&&decode(f.bytes.data(),f.size,x)&&x.response);
    m.size=37;assert(!encode(m,f));
    uint8_t nonce[16]{},digest[32]{};nonce[0]=9;digest[31]=5;
    auto a=auth_message(Op::begin,nonce,0x1234,0x8765,digest);
    assert(a[8]==3&&a[9]==9&&get(a.data()+25,8)==0x1234&&get(a.data()+33,4)==0x8765&&a[68]==5);
    assert(a!=auth_message(Op::activate,nonce,0x1234,0x8765,digest));
}
