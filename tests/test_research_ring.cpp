#include "research_ring.hpp"
#include <cassert>
using namespace ciq;
int main(){
    using R=ResearchRing<int>;
    R::Entry storage[3]{},out[3]{};
    R ring(storage,3);
    auto p=ring.read(0,out,3);
    assert(p.valid&&p.count==0&&p.oldest==0&&p.newest==0);
    assert(ring.append(10)&&ring.append(20)&&ring.append(30));
    p=ring.read(0,out,2);
    assert(p.valid&&p.count==2&&p.next_cursor==2&&p.lost==0&&out[0].seq==1&&out[0].value==10&&out[1].value==20);
    assert(ring.append(40)&&ring.append(50));
    p=ring.read(0,out,3);
    assert(p.valid&&p.oldest==3&&p.newest==5&&p.overwritten==2&&p.lost==2&&p.count==3);
    assert(out[0].seq==3&&out[0].value==30&&out[2].seq==5&&out[2].value==50);
    p=ring.read(2,out,1);assert(p.valid&&p.lost==0&&p.count==1&&p.next_cursor==3);
    p=ring.read(3,out,3);assert(p.valid&&p.count==2&&p.next_cursor==5);
    p=ring.read(5,out,3);assert(p.valid&&p.count==0&&p.next_cursor==5);
    p=ring.read(6,out,3);assert(!p.valid);
    p=ring.read(0,nullptr,3);assert(!p.valid);
    p=ring.read(0,nullptr,0);assert(p.valid&&p.lost==2&&p.next_cursor==2&&p.count==0);
    R empty(nullptr,3);assert(!empty.append(1));
    R::Entry one[1]{};R single(one,1);assert(single.append(11)&&single.append(12));
    p=single.read(0,out,3);assert(p.lost==1&&p.count==1&&out[0].seq==2&&out[0].value==12);
}
