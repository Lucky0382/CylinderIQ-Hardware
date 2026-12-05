#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
namespace tapota {
constexpr uint8_t request_cmd=0x10,response_cmd=0x11;
constexpr size_t max_frame=61,max_data=38;
enum class Op:uint8_t {status=1,manifest=2,begin=3,data=4,finish=5,activate=6,confirm=7,discard=8};
enum class Code:uint8_t {ok=0,invalid=1,busy=2,auth=3,sequence=4,storage=5,verify=6,unavailable=7};
constexpr uint8_t active_flag=1,staged_flag=2,trial_flag=4,ready_flag=8;
struct Message {
    Op op=Op::status;bool response=false;uint32_t request=0;uint64_t session=0;
    uint32_t offset=0;uint8_t size=0;std::array<uint8_t,max_data> data{};
};
struct Frame {std::array<uint8_t,max_frame> bytes{};size_t size=0;};
inline void put(uint8_t* p,uint64_t v,size_t n){for(size_t i=0;i<n;++i)p[i]=uint8_t(v>>(i*8));}
inline uint64_t get(const uint8_t* p,size_t n){uint64_t v=0;for(size_t i=0;i<n;++i)v|=uint64_t(p[i])<<(i*8);return v;}
inline uint32_t crc(const uint8_t* p,size_t n){uint32_t c=0xffffffffu;for(size_t i=0;i<n;++i){c^=p[i];for(unsigned j=0;j<8;++j)c=(c>>1)^((c&1)?0xedb88320u:0);}return c^0xffffffffu;}
inline bool valid(const Message& m){
    auto op=uint8_t(m.op);
    if(op<1||op>8||!m.request||!m.session||m.size>max_data)return false;
    if(m.response)return m.size==(m.op==Op::status?38:1)&&m.data[0]<=uint8_t(Code::unavailable);
    switch(m.op){
        case Op::status:case Op::finish:return m.size==0&&m.offset==0;
        case Op::manifest:return m.size==32&&m.offset>=256;
        case Op::begin:case Op::activate:case Op::confirm:case Op::discard:return m.size==32&&m.offset==0;
        case Op::data:return m.size>=1&&m.offset<=UINT32_MAX-m.size;
    }
    return false;
}
inline bool encode(const Message& m,Frame& f){
    if(!valid(m))return false;
    Frame a{};a.bytes[0]=1;a.bytes[1]=uint8_t(m.op)|(m.response?0x80:0);
    put(a.bytes.data()+2,m.request,4);put(a.bytes.data()+6,m.session,8);
    put(a.bytes.data()+14,m.offset,4);a.bytes[18]=m.size;
    std::memcpy(a.bytes.data()+19,m.data.data(),m.size);
    a.size=23+m.size;put(a.bytes.data()+19+m.size,crc(a.bytes.data(),19+m.size),4);f=a;return true;
}
inline bool decode(const uint8_t* p,size_t n,Message& m){
    if(!p||n<23||n>max_frame||p[0]!=1||p[18]>max_data||n!=size_t(23+p[18])||get(p+n-4,4)!=crc(p,n-4))return false;
    Message a;a.op=static_cast<Op>(p[1]&0x7f);a.response=(p[1]&0x80)!=0;a.request=uint32_t(get(p+2,4));
    a.session=get(p+6,8);a.offset=uint32_t(get(p+14,4));a.size=p[18];std::memcpy(a.data.data(),p+19,a.size);
    if(!valid(a))return false;
    m=a;return true;
}
// Auth message: domain[8], op[1], nonce[16], session LE64, length LE32, SHA256[32].
using AuthMessage=std::array<uint8_t,69>;
inline AuthMessage auth_message(Op op,const uint8_t* nonce,uint64_t session,uint32_t length,const uint8_t* digest){
    AuthMessage b{};std::memcpy(b.data(),"TAPOTA01",8);b[8]=uint8_t(op);std::memcpy(b.data()+9,nonce,16);
    put(b.data()+25,session,8);put(b.data()+33,length,4);std::memcpy(b.data()+37,digest,32);return b;
}
class Cursor {
    uint32_t length_=0,next_=0,previous_=0;uint8_t size_=0;std::array<uint8_t,max_data> data_{};
public:
    enum class Result {next,duplicate,reject};
    void reset(uint32_t length){length_=length;next_=previous_=0;size_=0;}
    Result check(const Message& m)const{
        if(m.op!=Op::data||m.response||!valid(m)||m.offset>length_||m.size>length_-m.offset)return Result::reject;
        if(m.offset==next_)return Result::next;
        if(size_&&m.offset==previous_&&m.size==size_&&!std::memcmp(data_.data(),m.data.data(),size_))return Result::duplicate;
        return Result::reject;
    }
    bool commit(const Message& m){if(check(m)!=Result::next)return false;previous_=m.offset;size_=m.size;data_=m.data;next_+=m.size;return true;}
    uint32_t next()const{return next_;}
    bool complete()const{return length_&&length_==next_;}
};
}
