#include "device_roles.hpp"
#include <cassert>
using namespace ciq;
int main(){
    ImmersionRoles r{},n{};Ieee a{{1}},b{{2}},bad{};bad.fill(255);
    assert(next_roles(r,0,a,b,n));assert(n.revision==1&&n.upper==a&&n.lower==b);
    assert(!next_roles(n,0,b,a,r));assert(!next_roles(n,1,a,a,r));assert(!next_roles(n,1,bad,b,r));
    auto bytes=encode_roles(n);assert(decode_roles(bytes.data(),bytes.size(),r));
    assert(r.revision==1&&r.upper==a&&r.lower==b);
    bytes[9]^=1;assert(!decode_roles(bytes.data(),bytes.size(),r));assert(r.upper==a);
    assert(next_roles(r,1,b,a,n)&&n.upper==b&&n.lower==a);
    assert(next_roles(n,2,{},a,r)&&empty_ieee(r.upper));
    r.revision=UINT32_MAX;assert(!next_roles(r,UINT32_MAX,a,b,n));
}
