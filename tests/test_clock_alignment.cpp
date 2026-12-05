#include "clock_alignment.hpp"
#include <cassert>
using namespace ciq;
static ClockExchange exchange(uint64_t remote,int64_t offset,uint64_t latency=10){
    const auto ref=uint64_t(int64_t(remote)+offset);
    return {ref-latency,remote,remote,ref+latency};
}
int main(){
    AlignmentBuilder none(1000);assert(none.result().quality==AlignmentQuality::unavailable);
    AlignmentBuilder one(1000);one.add(1,exchange(1000,500));
    auto a=one.result();assert(a.quality==AlignmentQuality::valid&&a.estimate_s3_ms==1500&&a.uncertainty_ms==13&&!a.drift_known);
    AlignmentBuilder two(61000);two.add(1,exchange(1000,500));two.add(2,exchange(121000,512));
    a=two.result();assert(a.quality==AlignmentQuality::valid&&a.min_s3_ms<=61506&&a.max_s3_ms>=61506);
    assert(a.drift_known&&a.drift_min_ppm<=100&&a.drift_max_ppm>=100&&a.first_seq==1&&a.last_seq==2);
    AlignmentBuilder reverse(61000);reverse.add(2,exchange(121000,512));reverse.add(1,exchange(1000,500));
    assert(reverse.result().min_s3_ms==a.min_s3_ms&&reverse.result().max_s3_ms==a.max_s3_ms);
    AlignmentBuilder stale(400000);stale.add(1,exchange(1000,500));assert(stale.result().quality==AlignmentQuality::stale);
    AlignmentBuilder inconsistent(10000);inconsistent.add(1,exchange(10000,500));inconsistent.add(2,exchange(10001,1000));
    assert(inconsistent.result().quality==AlignmentQuality::inconsistent);
    AlignmentBuilder uncertain(10000);uncertain.add(1,exchange(10000,500,200));assert(uncertain.result().quality==AlignmentQuality::uncertain);
    AlignmentBuilder negative(10000);negative.add(1,exchange(10000,-500));assert(negative.result().estimate_s3_ms==9500);
    AlignmentBuilder invalid(UINT64_MAX);invalid.add(1,exchange(10000,500));assert(invalid.result().quality==AlignmentQuality::unavailable);
    AlignmentBuilder boundary(301000);boundary.add(1,exchange(1000,500));assert(boundary.result().used==1&&boundary.result().uncertainty_ms==73);
}
