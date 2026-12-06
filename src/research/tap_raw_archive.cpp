#include "tap_raw_archive.hpp"
#include "telemetry_spool.hpp"
#include "../../src_c6/research/tap_raw_wire.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "research_ring.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <algorithm>
#include <atomic>
#include <new>
namespace ciq {
namespace {
struct Record {TapRawFrame frame{};uint64_t received_ms=0;};
using Ring=ResearchRing<Record>;
Ring* ring=nullptr;
SemaphoreHandle_t mutex=nullptr;
RawLinkCursor link;
char boot_id[33]{};
std::atomic<uint32_t> rejected{0},dropped{0};
size_t allocated=0;
cJSON* meta(){
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"available",ring!=nullptr);
    cJSON_AddStringToObject(o,"boot_id",boot_id);
    cJSON_AddNumberToObject(o,"capacity",ring?ring->capacity():0);cJSON_AddNumberToObject(o,"allocated_bytes",allocated);
    ciqdiag::add_u64(o,"oldest",ring?ring->oldest():0);ciqdiag::add_u64(o,"newest",ring?ring->newest():0);
    ciqdiag::add_u64(o,"overwritten",ring?ring->overwritten():0);ciqdiag::add_u64(o,"rejected",rejected.load());
    ciqdiag::add_u64(o,"dropped",dropped.load());ciqdiag::add_u64(o,"link_missing",link.missing);
    ciqdiag::add_u64(o,"link_duplicates",link.duplicates);ciqdiag::add_u64(o,"c6_boot_changes",link.boot_changes);
    return o;
}
}
void tap_raw_archive_init(){
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    const auto info=archive_info();std::memcpy(boot_id,info.boot_id,sizeof(boot_id));if(!boot_id[0])return;
    constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    const auto free=heap_caps_get_free_size(caps),largest=heap_caps_get_largest_free_block(caps);
    size_t budget=std::min(size_t(1536*1024),std::min(free/2,largest/2));
    while(budget>=128*1024){
        const auto count=budget/sizeof(Ring::Entry);
        auto* storage=static_cast<Ring::Entry*>(heap_caps_malloc(count*sizeof(Ring::Entry),caps));
        if(storage){
            for(size_t i=0;i<count;++i)new(storage+i) Ring::Entry{};
            ring=new(std::nothrow) Ring(storage,count);
            if(!ring){heap_caps_free(storage);return;}
            allocated=count*sizeof(Ring::Entry);return;
        }
        budget/=2;
    }
}
void tap_raw_archive_ingest(const char* hex){
    const uint64_t received=uint64_t(esp_timer_get_time()/1000);
    TapRaw r;Record entry;
    if(!parse_raw_hex(hex,r)||!encode_tap_raw(r,entry.frame)){++rejected;return;}
    if(!mutex||!ring||xSemaphoreTake(mutex,0)!=pdTRUE){++dropped;return;}
    entry.received_ms=received;
    if(link.accept(r)){
        if(!ring->append(entry))++dropped;
        else spool_offer(spool_frame(SpoolStream::tap,ring->newest(),entry.received_ms,entry.frame.bytes.data(),entry.frame.size));
    }
    xSemaphoreGive(mutex);
}
ThermalScan tap_thermal_scan(const Ieee& ieee,const tapiq::SampleRom& rom,uint64_t leaf_boot,
    uint64_t start,uint64_t stop,OutletPath path,double threshold,double ambient){
    ThermalScan result;
    if(!ring||!mutex||!leaf_boot||start>=stop||stop-start>900000)return result;
    constexpr size_t chunk=8;
    auto* entries=new(std::nothrow) Ring::Entry[chunk];if(!entries)return result;
    xSemaphoreTake(mutex,portMAX_DELAY);result.oldest=ring->oldest();result.newest=ring->newest();xSemaphoreGive(mutex);
    result.available=true;
    OutletThermal detector(start,stop,path,threshold,ambient);
    uint64_t cursor=result.oldest?result.oldest-1:0;
    bool intact=true;unsigned passes=0;
    while(cursor<result.newest){
        xSemaphoreTake(mutex,portMAX_DELAY);
        auto page=ring->read(cursor,entries,chunk);
        xSemaphoreGive(mutex);
        if(!page.valid||page.lost||!page.count){intact=false;break;}
        for(size_t i=0;i<page.count&&entries[i].seq<=result.newest;++i){
            TapRaw r;const auto& f=entries[i].value.frame;
            if(!decode_tap_raw(f.bytes.data(),f.size,r)){intact=false;break;}
            if(r.kind!=1||r.ieee!=ieee||r.sample.boot!=leaf_boot)continue;
            const auto& b=r.sample;
            if(b.attempt_ms<start&&start-b.attempt_ms>thermal_baseline_max_ms+65535)continue;

            ThermalPoint p{b.seq,b.attempt_ms,0,false};
            for(unsigned j=0;j<b.count;++j){const auto& q=b.readings[j];if(q.rom!=rom)continue;
                p.ms=b.attempt_ms+q.read_delta;p.c=double(q.raw16)/16.0;p.valid=b.scan_ok&&q.quality==0;break;}
            result.latest_leaf_ms=std::max(result.latest_leaf_ms,p.ms);
            if(p.ms>stop&&p.ms-stop>thermal_cooling_window_ms)continue;
            detector.add(p);++result.matched;
        }
        if(!intact)break;
        cursor=page.next_cursor;
        if(++passes%16==0)vTaskDelay(1); // avoid monopolizing HTTP core during a full ring scan
    }
    delete[] entries;
    result.complete_scan=intact;
    result.arrival=detector.arrival();result.cooling=detector.cooling();
    if(!intact){result.arrival.quality=ThermalQuality::gap;result.cooling.quality=ThermalQuality::gap;}
    return result;
}
cJSON* tap_raw_archive_status(){
    if(!mutex)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);auto* o=meta();xSemaphoreGive(mutex);return o;
}
cJSON* tap_raw_archive_page(const char* boot,uint64_t after,unsigned limit){
    if(!ring||!mutex||!limit||limit>16)return nullptr;
    // Page allocation is heap-backed to keep HTTP stack use bounded.
    auto* entries=new(std::nothrow) Ring::Entry[limit];if(!entries)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    Ring::Page page{};
    const bool identity=(!boot||!*boot)?after==0:std::strcmp(boot,boot_id)==0;
    if(identity)page=ring->read(after,entries,limit);
    else page.next_cursor=after;
    auto* o=meta();xSemaphoreGive(mutex);
    if(!o){delete[] entries;return nullptr;}
    cJSON_AddBoolToObject(o,"cursor_valid",page.valid);
    ciqdiag::add_u64(o,"next_cursor",page.next_cursor);ciqdiag::add_u64(o,"lost",page.lost);
    cJSON_AddBoolToObject(o,"more",page.valid&&page.next_cursor<page.newest);
    cJSON_AddNumberToObject(o,"record_count",page.count);
    auto* rows=cJSON_AddArrayToObject(o,"records");bool ok=rows!=nullptr;
    for(size_t i=0;ok&&i<page.count;++i){
        TapRaw r;char hex[347];
        if(!decode_tap_raw(entries[i].value.frame.bytes.data(),entries[i].value.frame.size,r)||!raw_hex(r,hex)){ok=false;break;}
        auto* row=cJSON_CreateObject();if(!row){ok=false;break;}
        if(!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);ok=false;break;}
        ciqdiag::add_u64(row,"seq",entries[i].seq);ciqdiag::add_u64(row,"s3_rx_ms",entries[i].value.received_ms);
        if(!cJSON_AddStringToObject(row,"frame",hex))ok=false;
    }
    delete[] entries;if(!ok){cJSON_Delete(o);return nullptr;}return o;
}
}
