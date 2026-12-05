#include "ota_uart_wire.hpp"
#include <cassert>
using namespace iqota;
int main(){
    Begin b;b.id[0]=1;b.id[15]=255;b.length=2049;b.digest[7]=42;
    auto s=encode_begin(b);Begin got;assert(parse_begin(s.data(),got)&&got.id==b.id&&got.length==2049&&got.digest==b.digest);
    s[33]='z';assert(!parse_begin(s.data(),got));s=encode_begin(b);s[32]=';';assert(!parse_begin(s.data(),got));
    ChunkText frame;Chunk c;std::array<uint8_t,chunk_max> data{};data[100]=0xff;
    assert(encode_chunk(b.id,0,data.data(),data.size(),frame)&&parse_chunk(frame.data(),c)&&c.size==1024&&c.bytes==data);
    Cursor cursor;cursor.begin(b.length);assert(cursor.check(c)==Cursor::Result::next&&cursor.commit(c)&&cursor.next()==1024);
    assert(cursor.check(c)==Cursor::Result::duplicate&&!cursor.commit(c));c.bytes[0]=1;assert(cursor.check(c)==Cursor::Result::reject);
    assert(encode_chunk(b.id,2048,data.data(),1,frame)&&parse_chunk(frame.data(),c)&&cursor.check(c)==Cursor::Result::reject);
    assert(encode_chunk(b.id,1024,data.data(),1024,frame)&&parse_chunk(frame.data(),c)&&cursor.commit(c));
    assert(encode_chunk(b.id,2048,data.data(),1,frame)&&parse_chunk(frame.data(),c)&&cursor.commit(c)&&cursor.complete());
    assert(cursor.check(c)==Cursor::Result::duplicate);c.offset=2049;assert(cursor.check(c)==Cursor::Result::reject);
    assert(!encode_chunk(b.id,UINT32_MAX,data.data(),2,frame));
    assert(!encode_chunk(Session{},0,data.data(),1,frame));
    assert(!parse_chunk("00000000000000000000000000000000:00000000:00",c));
    assert(!parse_chunk("01000000000000000000000000000000:00000000:0",c));
}
