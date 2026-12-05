#include "clock_math.hpp"
#include <cassert>
int main(){
    ciq::ClockBounds b{};
    assert(ciq::clock_bounds({1000,510,530,1040},b));
    assert(b.min_offset_ms==488&&b.max_offset_ms==512&&b.residual_ms==20);
    assert(ciq::clock_bounds({100,5000,5005,115},b)&&b.min_offset_ms<0&&b.max_offset_ms<0);
    assert(ciq::clock_bounds({0,0,0,0},b));
    assert(!ciq::clock_bounds({100,50,80,110},b));
    assert(!ciq::clock_bounds({10,0,0,9},b));
    assert(!ciq::clock_bounds({0,5,4,10},b));
    assert(!ciq::clock_bounds({0,0,0,1001},b));
    assert(!ciq::clock_bounds({UINT64_MAX,0,0,UINT64_MAX},b));
}
