#include "commissioning_gate.hpp"
#include <cassert>
using namespace ciq;
int main() {
    CommissioningGesture g;
    assert(!g.update(true,0));
    assert(!g.update(true,4000));
    assert(!g.update(false,4100));
    assert(!g.update(false,4150));
    assert(!g.update(true,4200));
    assert(!g.update(true,7199));
    assert(g.update(true,7200));
    assert(!g.update(true,9000));
    assert(!g.update(false,9100));
    assert(!g.update(false,9150));
    assert(!g.update(true,9200));
    assert(g.update(true,12200));
    CommissioningRequest pending;
    char out[33]{};
    const char* claim="0123456789abcdef0123456789abcdef";
    assert(!pending.consume(out,0));
    assert(pending.request(claim,10));
    assert(!pending.request(claim,11));
    assert(pending.consume(out,60009));
    assert(std::strcmp(out,claim)==0);
    assert(!pending.consume(out,60009));
    assert(pending.request(claim,70000));
    assert(!pending.consume(out,130000));
    assert(pending.request(claim,130001));
    pending.clear();assert(!pending.consume(out,130002));
    CommissioningGate a;
    const char* token="0123456789abcdef0123456789abcdef";
    assert(!a.authorize(token,0));
    a.open(token,100);
    assert(a.authorize(token,100));
    assert(!a.authorize("0123456789abcdef0123456789abcdee",100));
    assert(!a.authorize(nullptr,100));
    assert(!a.authorize(token,99));
    assert(a.authorize(token,300099));
    assert(!a.authorize(token,300100));
    a.open(token,400000);a.close();
    assert(!a.authorize(token,400001));
    a.open("short",500000);assert(!a.active(500000));
}
