#include "meter_archive.hpp"
#include "../../src_c6/research/meter_archive_wire.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "research_ring.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <atomic>
#include <new>
namespace ciq {
namespace {
struct Record {MeterBytes bytes{};uint64_t received_ms=0;};
using Ring=ResearchRing<Record>;
Ring* ring=nullptr;SemaphoreHandle_t mutex=nullptr;
char boot_id[33]{};
size_t allocated=0;
uint64_t c6_boot=0,last_seq=0,missing=0,duplicates=0,boot_changes=0;
std::atomic<uint32_t> rejected{0},dropped{0};
cJSON* meta(){
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"available",ring!=nullptr);cJSON_AddStringToObject(o,"boot_id",boot_id);
    cJSON_AddNumberToObject(o,"capacity",ring?ring->capacity():0);cJSON_AddNumberToObject(o,"allocated_bytes",allocated);
    ciqdiag::add_u64(o,"oldest",ring?ring->oldest():0);ciqdiag::add_u64(o,"newest",ring?ring->newest():0);
    ciqdiag::add_u64(o,"overwritten",ring?ring->overwritten():0);ciqdiag::add_u64(o,"dropped",dropped.load());
    ciqdiag::add_u64(o,"rejected",rejected.load());ciqdiag::add_u64(o,"link_missing",missing);ciqdiag::add_u64(o,"link_duplicates",duplicates);
    ciqdiag::add_u64(o,"c6_boot_changes",boot_changes);ciqdiag::add_u64(o,"c6_boot",c6_boot);ciqdiag::add_u64(o,"last_forward_seq",last_seq);
    return o;
}
}
void meter_archive_init(){
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    const auto info=archive_info();std::memcpy(boot_id,info.boot_id,sizeof(boot_id));if(!boot_id[0])return;
    constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    size_t budget=std::min(size_t(768*1024),std::min(heap_caps_get_free_size(caps)/2,heap_caps_get_largest_free_block(caps)/2));
    while(budget>=64*1024){
        const size_t count=budget/sizeof(Ring::Entry);
        auto* entries=static_cast<Ring::Entry*>(heap_caps_malloc(count*sizeof(Ring::Entry),caps));
        if(entries){
            for(size_t i=0;i<count;++i)new(entries+i) Ring::Entry{};
            ring=new(std::nothrow) Ring(entries,count);if(!ring){heap_caps_free(entries);return;}
            allocated=count*sizeof(Ring::Entry);return;
        }
        budget/=2;
    }
}
void meter_archive_ingest(const char* hex){
    Record record;record.received_ms=uint64_t(esp_timer_get_time()/1000);MeterRecord r;
    if(!parse_meter_hex(hex,record.bytes,r)){++rejected;return;}
    if(!mutex||!ring||xSemaphoreTake(mutex,0)!=pdTRUE){++dropped;return;}
    if(r.boot<c6_boot||(r.boot==c6_boot&&r.seq<=last_seq)){++duplicates;xSemaphoreGive(mutex);return;}
    if(r.boot!=c6_boot){if(c6_boot)++boot_changes;c6_boot=r.boot;last_seq=0;}
    const auto gap=r.seq-last_seq-1;missing=gap>UINT64_MAX-missing?UINT64_MAX:missing+gap;last_seq=r.seq;
    if(!ring->append(record))++dropped;
    xSemaphoreGive(mutex);
}
cJSON* meter_archive_status(){
    if(!mutex)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);auto* o=meta();xSemaphoreGive(mutex);return o;
}
cJSON* meter_archive_page(const char* boot,uint64_t after,unsigned limit){
    if(!mutex||!ring||!limit||limit>16)return nullptr;
    auto* entries=new(std::nothrow) Ring::Entry[limit];if(!entries)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    Ring::Page page{};
    const bool identity=(!boot||!*boot)?after==0:std::strcmp(boot,boot_id)==0;
    if(identity)page=ring->read(after,entries,limit);else page.next_cursor=after;
    auto* o=meta();xSemaphoreGive(mutex);
    if(!o){delete[] entries;return nullptr;}
    cJSON_AddBoolToObject(o,"cursor_valid",page.valid);ciqdiag::add_u64(o,"next_cursor",page.next_cursor);ciqdiag::add_u64(o,"lost",page.lost);
    cJSON_AddBoolToObject(o,"more",page.valid&&page.next_cursor<page.newest);cJSON_AddNumberToObject(o,"record_count",page.count);
    auto* rows=cJSON_AddArrayToObject(o,"records");bool ok=rows!=nullptr;
    for(size_t i=0;ok&&i<page.count;++i){
        char hex[137];meter_hex(entries[i].value.bytes,hex);
        auto* row=cJSON_CreateObject();if(!row){ok=false;break;}
        if(!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);ok=false;break;}
        ciqdiag::add_u64(row,"seq",entries[i].seq);ciqdiag::add_u64(row,"s3_rx_ms",entries[i].value.received_ms);
        if(!cJSON_AddStringToObject(row,"frame",hex))ok=false;
    }
    delete[] entries;if(!ok){cJSON_Delete(o);return nullptr;}return o;
}
}
