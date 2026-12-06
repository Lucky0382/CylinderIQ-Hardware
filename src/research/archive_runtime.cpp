#include "archive_runtime.hpp"
#include "telemetry_spool.hpp"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

namespace ciq {
static constexpr const char* TAG="research_archive";
static SemaphoreHandle_t mutex=nullptr;
static ArchiveRing* ring=nullptr;
static ArchiveSampler sampler;
static ArchiveInfo meta;
static std::atomic<uint32_t> dropped{0};

static ArchiveInfo info_locked() {
    ArchiveInfo i=meta;
    i.dropped=dropped.load(std::memory_order_relaxed);
    if(ring){i.oldest=ring->oldest();i.newest=ring->newest();i.overwritten=ring->overwritten();}
    return i;
}
bool archive_init() {
    if(mutex)return ring!=nullptr;
    mutex=xSemaphoreCreateMutex();
    if(!mutex)return false;
    uint8_t random[16];
    esp_fill_random(random,sizeof(random));
    for(size_t i=0;i<sizeof(random);++i)
        snprintf(meta.boot_id+i*2,3,"%02x",static_cast<unsigned>(random[i]));
    constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    constexpr size_t max_bytes=2560*1024; // reserve PSRAM for HTTP/BLE JSON
    constexpr size_t min_bytes=64*1024;
    const size_t free=heap_caps_get_free_size(caps);
    const size_t largest=heap_caps_get_largest_free_block(caps);
    // Reserve at least half the free PSRAM for network and future archives.
    size_t budget=std::min(max_bytes,std::min(free/2,largest/2));
    while(budget>=min_bytes) {
        const size_t count=budget/sizeof(ArchiveRing::Entry);
        auto* buffer=static_cast<ArchiveRing::Entry*>(heap_caps_malloc(count*sizeof(ArchiveRing::Entry),caps));
        if(buffer) {
            // Establish C++ object lifetimes in allocated storage.
            for(size_t i=0;i<count;++i)::new(static_cast<void*>(buffer+i)) ArchiveRing::Entry{};
            ring=new(std::nothrow) ArchiveRing(buffer,count);
            if(!ring){heap_caps_free(buffer);return false;}
            meta.available=true;meta.capacity=count;meta.allocated_bytes=count*sizeof(ArchiveRing::Entry);
            ESP_LOGI(TAG,"Archive %u records, %u bytes in PSRAM",unsigned(count),unsigned(meta.allocated_bytes));
            return true;
        }
        budget/=2;
    }
    ESP_LOGW(TAG,"No sufficient PSRAM; archive unavailable");
    return false;
}
void archive_observe(ArchiveRecord r) {
    if(!ring)return;
    // Single producer; never delay 10 ms flow polling for an HTTP client.
    r.reasons=sampler.observe(r);
    if(!r.reasons)return;
    if(xSemaphoreTake(mutex,0)!=pdTRUE) {
        dropped.fetch_add(1,std::memory_order_relaxed);return;
    }
    if(!ring->append(r))dropped.fetch_add(1,std::memory_order_relaxed);
    else spool_offer(spool_model(ring->newest(),r));
    xSemaphoreGive(mutex);
}
ArchiveInfo archive_info() {
    if(!mutex)return meta;
    xSemaphoreTake(mutex,portMAX_DELAY);auto i=info_locked();xSemaphoreGive(mutex);return i;
}
ArchiveRead archive_read(const char* boot,uint64_t after,ArchiveRing::Entry* out,size_t limit,
                         ArchiveInfo& info,ArchiveRing::Page& page) {
    if(!mutex||!ring)return ArchiveRead::unavailable;
    if(limit==0||limit>archive_page_limit||!out)return ArchiveRead::invalid_cursor;
    if(xSemaphoreTake(mutex,pdMS_TO_TICKS(100)+1)!=pdTRUE)return ArchiveRead::busy;
    info=info_locked();
    const bool match=boot&&*boot&&strcmp(boot,info.boot_id)==0;
    if((boot&&*boot&&!match)||(after&&!match)){
        xSemaphoreGive(mutex);return ArchiveRead::wrong_boot;
    }
    page=ring->read(after,out,limit);
    xSemaphoreGive(mutex);
    return page.valid?ArchiveRead::ok:ArchiveRead::invalid_cursor;
}
}
