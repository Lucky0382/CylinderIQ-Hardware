#include "clock_archive.hpp"
#include "telemetry_spool.hpp"
#include "clock_math.hpp"
#include "research_ring.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "../uart_bridge.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <new>
namespace ciq {
namespace {
struct Anchor {char ieee_wire[17]{};uint64_t remote_boot=0;ClockExchange times{};ClockBounds bounds{};};
using Ring=ResearchRing<Anchor>;
constexpr unsigned capacity=2048;
Ring* ring=nullptr;
SemaphoreHandle_t mutex=nullptr;
char boot_id[33]{};
uint64_t failed=0,rejected=0,skipped=0;
uint64_t now_ms(){return uint64_t(esp_timer_get_time()/1000);}
bool read_u64(cJSON* o,const char* key,uint64_t& v){
    auto* x=cJSON_GetObjectItemCaseSensitive(o,key);
    if(!cJSON_IsString(x)||!x->valuestring[0])return false;
    uint64_t n=0;for(const char* p=x->valuestring;*p;++p){
        if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;
        n=n*10+unsigned(*p-'0');
    }
    v=n;return true;
}
void signed_string(cJSON* o,const char* key,int64_t n){
    char b[24];std::snprintf(b,sizeof(b),"%lld",static_cast<long long>(n));cJSON_AddStringToObject(o,key,b);
}
bool probe(const char* path,bool leaf,unsigned& inventory){
    Anchor a;char* body=nullptr;int status=503;
    a.times.t0=now_ms();
    const bool received=uart_bridge_request_c6("GET",path,"",&status,&body);
    a.times.t3=now_ms();
    auto* o=received&&status==200&&body?cJSON_ParseWithOpts(body,nullptr,1):nullptr;
    free(body);
    bool valid=o&&read_u64(o,"boot",a.remote_boot)&&a.remote_boot&&
        read_u64(o,"rx_ms",a.times.t1)&&read_u64(o,"tx_ms",a.times.t2)&&clock_bounds(a.times,a.bounds);
    if(valid&&leaf){
        const auto* x=cJSON_GetObjectItemCaseSensitive(o,"ieee_wire");
        valid=cJSON_IsString(x)&&std::strlen(x->valuestring)==16;
        if(valid)for(unsigned i=0;i<16;++i){const char c=x->valuestring[i];if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))valid=false;}
        if(valid)std::memcpy(a.ieee_wire,x->valuestring,17);
    }else if(valid){
        const auto* count=cJSON_GetObjectItemCaseSensitive(o,"inventory_count");
        valid=cJSON_IsNumber(count)&&count->valuedouble>=0&&count->valuedouble<=32&&count->valuedouble==count->valueint;
        if(valid)inventory=unsigned(count->valueint);
    }
    cJSON_Delete(o);
    xSemaphoreTake(mutex,portMAX_DELAY);
    if(valid){
        if(!ring->append(a)){++rejected;valid=false;}
        else {
            SpoolItem x;x.stream=SpoolStream::clock;x.seq=ring->newest();x.size=80;
            auto* p=x.payload.data();std::memcpy(p,a.ieee_wire,16);
            const uint64_t values[]={a.remote_boot,a.times.t0,a.times.t1,a.times.t2,a.times.t3,
                uint64_t(a.bounds.min_offset_ms),uint64_t(a.bounds.max_offset_ms),a.bounds.residual_ms};
            for(unsigned i=0;i<8;++i)spool_put(p+16+8*i,values[i],8);
            spool_offer(x);
        }
    }
    else if(received&&status==404&&leaf)++skipped;
    else if(!received||status!=200)++failed;
    else ++rejected;
    xSemaphoreGive(mutex);return valid;
}
void worker(void*){
    unsigned index=0,inventory=0;
    for(;;){
        vTaskDelay(pdMS_TO_TICKS(5000)+1);
        if(!probe("/research/clock",false,inventory))continue;
        if(inventory){
            char path[48];std::snprintf(path,sizeof(path),"/research/clock/tap/%u",index++%inventory);
            probe(path,true,inventory);
        }
    }
}
}
void clock_archive_init(){
    if(mutex)return;
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    auto info=archive_info();std::memcpy(boot_id,info.boot_id,sizeof(boot_id));
    if(!boot_id[0])return;
    auto* storage=static_cast<Ring::Entry*>(heap_caps_malloc(capacity*sizeof(Ring::Entry),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!storage)return;
    for(unsigned i=0;i<capacity;++i)new(storage+i) Ring::Entry{};
    ring=new(std::nothrow) Ring(storage,capacity);
    if(!ring){heap_caps_free(storage);return;}
    if(xTaskCreate(worker,"clock_probe",4096,nullptr,2,nullptr)!=pdPASS){delete ring;ring=nullptr;heap_caps_free(storage);}
}
Alignment clock_align(const char* s3_boot,const char* ieee,uint64_t remote_boot,uint64_t remote_ms){
    AlignmentBuilder builder(remote_ms);
    if(!mutex||!ring||!remote_boot||!s3_boot||std::strcmp(s3_boot,boot_id)!=0||!ieee)return builder.result();
    xSemaphoreTake(mutex,portMAX_DELAY);
    if(ring->oldest()){
        uint64_t after=ring->oldest()-1;
        Ring::Entry e{};
        for(size_t i=0;i<capacity;++i){
            const auto page=ring->read(after,&e,1);if(!page.valid||!page.count)break;
            const auto& a=e.value;
            if(a.remote_boot==remote_boot&&std::strcmp(a.ieee_wire,ieee)==0)builder.add(e.seq,a.times);
            after=page.next_cursor;
        }
    }
    xSemaphoreGive(mutex);
    return builder.result();
}
cJSON* clock_alignment_json(const char* s3_boot,const char* ieee,uint64_t remote_boot,uint64_t remote_ms){
    const auto a=clock_align(s3_boot,ieee,remote_boot,remote_ms);
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"boot_id",s3_boot?s3_boot:"");
    cJSON_AddStringToObject(o,"target",ieee&&*ieee?"tapiq":"ciq-c6");
    if(ieee&&*ieee)cJSON_AddStringToObject(o,"ieee_wire",ieee);else cJSON_AddNullToObject(o,"ieee_wire");
    ciqdiag::add_u64(o,"remote_boot",remote_boot);ciqdiag::add_u64(o,"remote_ms",remote_ms);
    cJSON_AddStringToObject(o,"quality",alignment_quality(a.quality));
    cJSON_AddBoolToObject(o,"valid",a.quality==AlignmentQuality::valid);
    cJSON_AddNumberToObject(o,"matched",a.matched);cJSON_AddNumberToObject(o,"used",a.used);
    cJSON_AddNumberToObject(o,"assumed_drift_ppm",clock_assumed_drift_ppm);
    cJSON_AddNumberToObject(o,"max_anchor_age_ms",clock_max_anchor_age_ms);
    cJSON_AddNumberToObject(o,"max_uncertainty_ms",clock_max_uncertainty_ms);
    if(a.used){ciqdiag::add_u64(o,"nearest_age_ms",a.nearest_age_ms);ciqdiag::add_u64(o,"first_anchor_seq",a.first_seq);ciqdiag::add_u64(o,"last_anchor_seq",a.last_seq);}
    if(a.quality==AlignmentQuality::valid||a.quality==AlignmentQuality::uncertain){
        ciqdiag::add_u64(o,"min_s3_ms",a.min_s3_ms);ciqdiag::add_u64(o,"max_s3_ms",a.max_s3_ms);
        ciqdiag::add_u64(o,"estimate_s3_ms",a.estimate_s3_ms);ciqdiag::add_u64(o,"uncertainty_ms",a.uncertainty_ms);
        signed_string(o,"min_offset_ms",a.min_offset_ms);signed_string(o,"max_offset_ms",a.max_offset_ms);
        if(a.drift_known){cJSON_AddNumberToObject(o,"drift_min_ppm",a.drift_min_ppm);cJSON_AddNumberToObject(o,"drift_max_ppm",a.drift_max_ppm);cJSON_AddNumberToObject(o,"drift_estimate_ppm",a.drift_estimate_ppm);}
    }
    return o;
}
cJSON* clock_archive_page(const char* boot,uint64_t after,unsigned limit){
    if(!mutex||!ring||!limit||limit>16)return nullptr;
    Ring::Entry entries[16];Ring::Page page{};uint64_t f=0,r=0,s=0;
    xSemaphoreTake(mutex,portMAX_DELAY);
    const bool match=boot&&*boot&&std::strcmp(boot,boot_id)==0;
    const bool valid=(!boot||!*boot)?after==0:match;
    if(valid)page=ring->read(after,entries,limit);
    else {page.oldest=ring->oldest();page.newest=ring->newest();page.overwritten=ring->overwritten();page.next_cursor=after;}
    f=failed;r=rejected;s=skipped;xSemaphoreGive(mutex);
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"boot_id",boot_id);cJSON_AddBoolToObject(o,"cursor_valid",page.valid);
    cJSON_AddNumberToObject(o,"capacity",capacity);ciqdiag::add_u64(o,"oldest",page.oldest);ciqdiag::add_u64(o,"newest",page.newest);
    ciqdiag::add_u64(o,"overwritten",page.overwritten);ciqdiag::add_u64(o,"lost",page.lost);ciqdiag::add_u64(o,"next_cursor",page.next_cursor);
    ciqdiag::add_u64(o,"failed",f);ciqdiag::add_u64(o,"rejected",r);ciqdiag::add_u64(o,"skipped",s);
    cJSON_AddBoolToObject(o,"more",page.valid&&page.next_cursor<page.newest);cJSON_AddNumberToObject(o,"record_count",page.count);
    auto* rows=cJSON_AddArrayToObject(o,"records");if(!rows){cJSON_Delete(o);return nullptr;}
    for(size_t i=0;i<page.count;++i){
        const auto& e=entries[i];const auto& a=e.value;
        auto* row=cJSON_CreateObject();if(!row){cJSON_Delete(o);return nullptr;}
        if(!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);cJSON_Delete(o);return nullptr;}
        ciqdiag::add_u64(row,"seq",e.seq);
        cJSON_AddStringToObject(row,"target",a.ieee_wire[0]?"tapiq":"ciq-c6");
        if(a.ieee_wire[0])cJSON_AddStringToObject(row,"ieee_wire",a.ieee_wire);else cJSON_AddNullToObject(row,"ieee_wire");
        ciqdiag::add_u64(row,"remote_boot",a.remote_boot);ciqdiag::add_u64(row,"t0",a.times.t0);ciqdiag::add_u64(row,"t1",a.times.t1);
        ciqdiag::add_u64(row,"t2",a.times.t2);ciqdiag::add_u64(row,"t3",a.times.t3);
        signed_string(row,"min_offset_ms",a.bounds.min_offset_ms);signed_string(row,"max_offset_ms",a.bounds.max_offset_ms);
        ciqdiag::add_u64(row,"residual_ms",a.bounds.residual_ms);
    }
    return o;
}
}
