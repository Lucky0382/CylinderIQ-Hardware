#include "flow_correlation_runtime.hpp"
#include "archive_runtime.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>
#include <new>
namespace ciq {
FlowMatch correlate_mains(const char* boot,uint64_t start,uint64_t stop,uint64_t end){
    FlowMatch failed;
    const auto initial=archive_info();
    if(!boot||std::strcmp(boot,initial.boot_id)||!initial.available||!initial.oldest||start>=stop||end<stop)return failed;
    auto* rows=new(std::nothrow) ArchiveRing::Entry[16];if(!rows)return failed;
    FlowCorrelation detector(start,stop,end);
    uint64_t cursor=initial.oldest-1;unsigned passes=0;bool intact=true;
    while(cursor<initial.newest){
        ArchiveInfo info{};ArchiveRing::Page p{};
        if(archive_read(boot,cursor,rows,16,info,p)!=ArchiveRead::ok||p.lost||!p.count||info.dropped!=initial.dropped){intact=false;break;}
        for(size_t i=0;i<p.count&&rows[i].seq<=initial.newest;++i)detector.add(rows[i].seq,rows[i].value);
        cursor=p.next_cursor;
        if(++passes%16==0)vTaskDelay(1);
    }
    delete[] rows;
    if(!intact||archive_info().dropped!=initial.dropped){failed.quality=FlowQuality::gap;return failed;}
    return detector.result();
}
}
