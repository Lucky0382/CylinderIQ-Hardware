#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <cstring>
namespace iqota {
constexpr size_t chunk_max=1024;
using Session=std::array<uint8_t,16>;
inline int hex_digit(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
inline bool decode_hex(const char* p,size_t n,uint8_t* out){
    if(!p||!out)return false;
    for(size_t i=0;i<n;++i){const int a=hex_digit(p[i*2]),b=hex_digit(p[i*2+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}
    return true;
}
inline void encode_hex(const uint8_t* p,size_t n,char* out){
    constexpr char digits[]="0123456789abcdef";
    for(size_t i=0;i<n;++i){out[2*i]=digits[p[i]>>4];out[2*i+1]=digits[p[i]&15];}
    out[2*n]=0;
}
inline bool session_valid(const Session& s){for(auto b:s)if(b)return true;return false;}
inline bool parse_session(const char* s,Session& out){
    Session a{};if(!s||strlen(s)!=32||!decode_hex(s,16,a.data())||!session_valid(a))return false;out=a;return true;
}
inline void u32_hex(uint32_t n,char* out){
    uint8_t bytes[4]={uint8_t(n>>24),uint8_t(n>>16),uint8_t(n>>8),uint8_t(n)};
    encode_hex(bytes,4,out);
}
inline bool parse_u32(const char* s,uint32_t& out){
    uint8_t bytes[4];if(!decode_hex(s,4,bytes))return false;
    out=uint32_t(bytes[0])<<24|uint32_t(bytes[1])<<16|uint32_t(bytes[2])<<8|bytes[3];return true;
}
struct Begin {Session id{};uint32_t length=0;std::array<uint8_t,32> digest{};};
inline bool parse_begin(const char* s,Begin& out){
    if(!s||strlen(s)!=106||s[32]!=':'||s[41]!=':')return false;
    Begin b;if(!decode_hex(s,16,b.id.data())||!session_valid(b.id)||!parse_u32(s+33,b.length)||
        b.length<256||!decode_hex(s+42,32,b.digest.data()))return false;
    out=b;return true;
}
using BeginText=std::array<char,107>;
inline BeginText encode_begin(const Begin& b){
    BeginText s{};encode_hex(b.id.data(),16,s.data());s[32]=':';u32_hex(b.length,s.data()+33);
    s[41]=':';encode_hex(b.digest.data(),32,s.data()+42);return s;
}
struct Chunk {Session id{};uint32_t offset=0;size_t size=0;std::array<uint8_t,chunk_max> bytes{};};
using ChunkText=std::array<char,43+2*chunk_max>;
inline bool encode_chunk(const Session& id,uint32_t offset,const uint8_t* p,size_t n,ChunkText& out){
    if(!session_valid(id)||!p||!n||n>chunk_max||offset>UINT32_MAX-n)return false;
    encode_hex(id.data(),16,out.data());out[32]=':';u32_hex(offset,out.data()+33);
    out[41]=':';encode_hex(p,n,out.data()+42);return true;
}
inline bool parse_chunk(const char* s,Chunk& out){
    if(!s)return false;
    const auto len=strlen(s);if(len<44||len>42+2*chunk_max||(len-42)%2||s[32]!=':'||s[41]!=':')return false;
    const size_t n=(len-42)/2;Session id{};uint32_t offset=0;
    if(!decode_hex(s,16,id.data())||!session_valid(id)||!parse_u32(s+33,offset)||offset>UINT32_MAX-n)return false;
    if(!decode_hex(s+42,n,out.bytes.data()))return false;
    out.id=id;out.offset=offset;out.size=n;return true;
}
// Only exactly contiguous writes or an identical retransmission of the last
// accepted chunk are allowed. Compare full bytes, not a weak checksum.
class Cursor {
public:
    enum class Result {next,duplicate,reject};
    void begin(uint32_t size){length_=size;next_=0;last_size_=0;}
    Result check(const Chunk& c)const{
        if(!c.size||c.size>chunk_max||c.offset>length_||c.size>length_-c.offset)return Result::reject;
        if(c.offset==next_)return Result::next;
        if(last_size_&&c.offset==next_-last_size_&&c.size==last_size_&&
           std::memcmp(last_.data(),c.bytes.data(),c.size)==0)return Result::duplicate;
        return Result::reject;
    }
    bool commit(const Chunk& c){
        if(check(c)!=Result::next)return false;
        std::memcpy(last_.data(),c.bytes.data(),c.size);last_size_=c.size;next_+=uint32_t(c.size);return true;
    }
    uint32_t next()const{return next_;}
    bool complete()const{return length_&&next_==length_;}
private:
    uint32_t length_=0,next_=0;size_t last_size_=0;std::array<uint8_t,chunk_max> last_{};
};
}
