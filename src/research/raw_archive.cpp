#include "raw_archive.hpp"
#include "telemetry_spool.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>

namespace ciq {
static SemaphoreHandle_t raw_mutex=nullptr;
static RawRing* raw_ring=nullptr;
static ArchiveInfo raw_meta;
static std::atomic<uint32_t> raw_dropped{0};

static ArchiveInfo raw_info_locked() {
    ArchiveInfo i=raw_meta;
    i.dropped=raw_dropped.load(std::memory_order_relaxed);
    if(raw_ring){i.oldest=raw_ring->oldest();i.newest=raw_ring->newest();i.overwritten=raw_ring->overwritten();}
    return i;
}
bool raw_archive_init() {
    if(raw_mutex)return raw_ring!=nullptr;
    const auto model=archive_info();
    std::memcpy(raw_meta.boot_id,model.boot_id,sizeof(raw_meta.boot_id));
    if(!raw_meta.boot_id[0])return false;
    raw_mutex=xSemaphoreCreateMutex();if(!raw_mutex)return false;
    constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    constexpr size_t max_bytes=1536*1024,min_bytes=64*1024; // reserve PSRAM for HTTP/BLE JSON
    const auto free=heap_caps_get_free_size(caps),largest=heap_caps_get_largest_free_block(caps);
    size_t budget=std::min(max_bytes,std::min(free/2,largest/2));
    while(budget>=min_bytes) {
        const size_t count=budget/sizeof(RawRing::Entry);
        auto* buffer=static_cast<RawRing::Entry*>(heap_caps_malloc(count*sizeof(RawRing::Entry),caps));
        if(buffer) {
            for(size_t i=0;i<count;++i)::new(static_cast<void*>(buffer+i)) RawRing::Entry{};
            raw_ring=new(std::nothrow) RawRing(buffer,count);
            if(!raw_ring){heap_caps_free(buffer);return false;}
            raw_meta.available=true;raw_meta.capacity=count;raw_meta.allocated_bytes=count*sizeof(RawRing::Entry);
            ESP_LOGI("raw_archive","%u raw records in PSRAM",unsigned(count));return true;
        }
        budget/=2;
    }
    return false;
}
void raw_archive_append(const RawSample* samples,size_t count) {
    if(!raw_ring||!samples||!count)return;
    // Sensor task is the only producer. Archive reads never hold the registry mutex.
    if(xSemaphoreTake(raw_mutex,pdMS_TO_TICKS(10)+1)!=pdTRUE){
        raw_dropped.fetch_add(static_cast<uint32_t>(count),std::memory_order_relaxed);return;
    }
    for(size_t i=0;i<count;++i){
        if(!raw_ring->append(samples[i]))raw_dropped.fetch_add(1,std::memory_order_relaxed);
        else spool_offer(spool_raw(raw_ring->newest(),samples[i]));
    }
    xSemaphoreGive(raw_mutex);
}
ArchiveInfo raw_archive_info() {
    if(!raw_mutex)return raw_meta;
    xSemaphoreTake(raw_mutex,portMAX_DELAY);auto i=raw_info_locked();xSemaphoreGive(raw_mutex);return i;
}
ArchiveRead raw_archive_read(const char* boot,uint64_t after,RawRing::Entry* out,size_t limit,
                             ArchiveInfo& info,RawRing::Page& page) {
    if(!raw_mutex||!raw_ring)return ArchiveRead::unavailable;
    if(!out||!limit||limit>archive_page_limit)return ArchiveRead::invalid_cursor;
    if(xSemaphoreTake(raw_mutex,pdMS_TO_TICKS(100)+1)!=pdTRUE)return ArchiveRead::busy;
    info=raw_info_locked();
    const bool match=boot&&*boot&&std::strcmp(boot,info.boot_id)==0;
    if((boot&&*boot&&!match)||(after&&!match)){
        xSemaphoreGive(raw_mutex);return ArchiveRead::wrong_boot;
    }
    page=raw_ring->read(after,out,limit);xSemaphoreGive(raw_mutex);
    return page.valid?ArchiveRead::ok:ArchiveRead::invalid_cursor;
}
}
