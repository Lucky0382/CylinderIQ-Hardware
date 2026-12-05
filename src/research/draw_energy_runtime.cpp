#include "draw_energy_runtime.hpp"
#include "archive_runtime.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>
#include <new>
namespace ciq {
DrawEvidence draw_evidence(const char* boot,uint64_t start,uint64_t stop,uint32_t revision,double threshold,double min_l,double estimate_l,double max_l){
    DrawEvidence result;
    const auto initial=archive_info();
    if(!boot||std::strcmp(boot,initial.boot_id)||!initial.available||!initial.oldest||start>=stop)return result;
    auto* rows=new(std::nothrow) ArchiveRing::Entry[16];if(!rows)return result;
    DrawEnergy energy(start,stop,revision,threshold);DrawComparison comparison(start,stop,revision);
    uint64_t cursor=initial.oldest-1;unsigned passes=0;bool intact=true;
    while(cursor<initial.newest){
        ArchiveInfo info{};ArchiveRing::Page page{};
        if(archive_read(boot,cursor,rows,16,info,page)!=ArchiveRead::ok||page.lost||!page.count||info.dropped!=initial.dropped){intact=false;break;}
        for(size_t i=0;i<page.count&&rows[i].seq<=initial.newest;++i){
            energy.add(rows[i].seq,rows[i].value);comparison.add(rows[i].seq,rows[i].value);
        }
        cursor=page.next_cursor;
        if(++passes%16==0)vTaskDelay(1);
    }
    delete[] rows;
    if(!intact||archive_info().dropped!=initial.dropped)return result;
    result.complete=true;result.source=energy.source();result.heat=energy.heat(min_l,estimate_l,max_l);result.comparison=comparison.result();return result;
}
}
