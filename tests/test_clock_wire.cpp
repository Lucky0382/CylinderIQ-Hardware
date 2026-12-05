#include "clock_wire.hpp"
#include <cassert>
int main(){
    using namespace iqclock;
    uint64_t nonce=0;const auto q=request(0x123456789abcdef0ULL);
    assert(decode_request(q.data(),q.size(),nonce)&&nonce==0x123456789abcdef0ULL);
    const auto bad=request(0);assert(!decode_request(bad.data(),bad.size(),nonce));
    Response r{nonce,5,100,110},out{};auto f=response(r);
    assert(decode_response(f.data(),f.size(),out)&&out.nonce==nonce&&out.boot==5&&out.rx_ms==100&&out.tx_ms==110);
    f[4]^=1;assert(!decode_response(f.data(),f.size(),out));
    f=response({nonce,5,110,100});assert(!decode_response(f.data(),f.size(),out));
    assert(!decode_response(f.data(),f.size()-1,out));
}
