#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace ciq {
// Caller owns storage and serializes access. Cursor is the last sequence
// durably stored by the consumer, scoped to the current boot ID.
template<class T> class ResearchRing {
    static_assert(std::is_trivially_copyable<T>::value,"records must be fixed-size values");
public:
    struct Entry { uint64_t seq; T value; };
    struct Page {
        uint64_t oldest=0,newest=0,overwritten=0,lost=0,next_cursor=0;
        size_t count=0;
        bool valid=false;
    };
    ResearchRing(Entry* buffer,size_t capacity): entries_(buffer),capacity_(buffer?capacity:0) {}
    size_t capacity() const { return capacity_; }
    uint64_t newest() const { return newest_; }
    uint64_t oldest() const { return count_?newest_-count_+1:0; }
    uint64_t overwritten() const { return newest_-count_; }
    bool append(const T& value) {
        if(!capacity_ || newest_==std::numeric_limits<uint64_t>::max())return false;
        const uint64_t next=newest_+1;
        entries_[index(next)]={next,value};
        newest_=next;
        if(count_<capacity_)++count_;
        return true;
    }
    // Copy a bounded page without mutating the ring. lost is the number of
    // records overwritten since this consumer's cursor, not an estimate.
    Page read(uint64_t after,Entry* out,size_t limit) const {
        Page p{};p.oldest=oldest();p.newest=newest_;p.overwritten=overwritten();p.next_cursor=after;
        if(after>newest_ || (limit&&!out))return p;
        p.valid=true;
        if(!count_)return p;
        if(after<p.oldest-1){p.lost=p.oldest-1-after;p.next_cursor=p.oldest-1;}
        while(p.count<limit && p.next_cursor<newest_) {
            const auto seq=p.next_cursor+1;
            out[p.count++]=entries_[index(seq)];p.next_cursor=seq;
        }
        return p;
    }
private:
    size_t index(uint64_t seq) const {return static_cast<size_t>((seq-1)%capacity_);}
    Entry* entries_;
    size_t capacity_,count_=0;
    uint64_t newest_=0;
};
}
