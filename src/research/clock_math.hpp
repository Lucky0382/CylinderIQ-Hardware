#pragma once
#include <cstdint>
#include <limits>
namespace ciq {
struct ClockExchange {uint64_t t0=0,t1=0,t2=0,t3=0;};
struct ClockBounds {int64_t min_offset_ms=0,max_offset_ms=0;uint64_t residual_ms=0;};
// Offset is S3 minus remote. Preserve raw timestamps; bounds assume monotonic
// clocks with negligible rate error over a short exchange, nonnegative transit
// times, and millisecond quantization. Rate error over long gaps is separate.
inline bool clock_bounds(const ClockExchange& x,ClockBounds& out){
    constexpr uint64_t safe=uint64_t(INT64_MAX)/2;
    if(x.t0>safe||x.t1>safe||x.t2>safe||x.t3>safe||x.t3<x.t0||x.t2<x.t1)return false;
    const auto elapsed=x.t3-x.t0,processing=x.t2-x.t1;
    if(elapsed>2000||processing>elapsed+2)return false;
    const auto residual=elapsed>=processing?elapsed-processing:0;
    if(residual>1000)return false;
    const auto lo=int64_t(x.t0)-int64_t(x.t1)-2;
    const auto hi=int64_t(x.t3)-int64_t(x.t2)+2;
    if(lo>hi)return false;
    out={lo,hi,residual};return true;
}
}
