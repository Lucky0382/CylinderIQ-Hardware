#include "meter_archive.hpp"
#include "telemetry_spool.hpp"
#include "../../src_c6/research/meter_archive_wire.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "research_ring.hpp"
#include "meter_interval.hpp"
#include "clock_archive.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
    else spool_offer(spool_frame(SpoolStream::meter,ring->newest(),record.received_ms,record.bytes.data(),record.bytes.size()));
    xSemaphoreGive(mutex);
}
cJSON* meter_interval_request(const cJSON* body,int& status){
    auto error=[&](int code,const char* message){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",message);return o;};
    const char* keys[]={"boot_id","c6_boot","start_c6_ms","stop_c6_ms","role_revision","upper_ieee","lower_ieee"};
    if(!cJSON_IsObject(body))return error(400,"invalid object");
    unsigned seen=0;
    for(auto* j=body->child;j;j=j->next){unsigned i=0;while(i<7&&(!j->string||std::strcmp(j->string,keys[i])))++i;
        if(i==7||(seen&(1u<<i)))return error(400,"unknown or duplicate field");
        seen|=1u<<i;}
    if(seen!=127)return error(400,"missing field");
    auto field=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(body,k);};
    auto number=[&](const char* k,uint64_t& out){auto* x=field(k);if(!cJSON_IsString(x)||!x->valuestring[0])return false;
        uint64_t n=0;for(const char* p=x->valuestring;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
        out=n;return true;};
    auto ieee=[&](const char* k,Ieee& out){auto* x=field(k);if(!cJSON_IsString(x)||std::strlen(x->valuestring)!=16)return false;
        auto nib=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
        for(size_t i=0;i<8;++i){const int a=nib(x->valuestring[2*i]),b=nib(x->valuestring[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}return valid_ieee(out);};
    uint64_t remote_boot=0,start=0,stop=0,revision=0;Ieee upper{},lower{};
    auto* boot=field("boot_id");
    if(!cJSON_IsString(boot)||std::strlen(boot->valuestring)!=32||!number("c6_boot",remote_boot)||!remote_boot||
       !number("start_c6_ms",start)||!number("stop_c6_ms",stop)||start>=stop||stop-start>3600000||stop>uint64_t(INT64_MAX)/2||
       !number("role_revision",revision)||!revision||revision>UINT32_MAX||!ieee("upper_ieee",upper)||!ieee("lower_ieee",lower)||upper==lower)
        return error(400,"invalid interval or identities");
    if(!mutex||!ring||std::strcmp(boot->valuestring,boot_id))return error(409,"original archive unavailable");
    const auto from=start>meter_counter_gap_ms?start-meter_counter_gap_ms:0,to=stop+meter_counter_gap_ms;
    MeterInterval u(start,stop,upper,1,uint32_t(revision)),l(start,stop,lower,2,uint32_t(revision));
    constexpr size_t chunk=16;auto* entries=new(std::nothrow) Ring::Entry[chunk];if(!entries)return error(503,"allocation failed");
    xSemaphoreTake(mutex,portMAX_DELAY);const auto oldest=ring->oldest(),newest=ring->newest();const auto drops=dropped.load();xSemaphoreGive(mutex);
    uint64_t cursor=oldest?oldest-1:0,previous=0,previous_ms=0,first_archive=0,last_archive=0;
    uint32_t queue_drops=0;bool intact=true,matched=false;unsigned passes=0;
    while(cursor<newest){
        xSemaphoreTake(mutex,portMAX_DELAY);const auto page=ring->read(cursor,entries,chunk);xSemaphoreGive(mutex);
        if(!page.valid||page.lost||!page.count){intact=false;break;}
        for(size_t i=0;i<page.count&&entries[i].seq<=newest;++i){
            MeterRecord r;const auto& b=entries[i].value.bytes;
            if(!decode_meter_record(b.data(),b.size(),r)){intact=false;break;}
            if(r.boot!=remote_boot||r.rx_ms<from||r.rx_ms>to)continue;
            if(!matched){matched=true;queue_drops=r.queue_drops;first_archive=entries[i].seq;}
            else if(r.seq!=previous+1||r.rx_ms<previous_ms||r.queue_drops!=queue_drops){intact=false;break;}
            if(r.role_revision!=revision||r.role==uint8_t(MeterRole::unknown)||
               (r.role==1&&r.ieee!=upper)||(r.role==2&&r.ieee!=lower)){intact=false;break;}
            previous=r.seq;previous_ms=r.rx_ms;last_archive=entries[i].seq;u.add(r);l.add(r);
        }
        if(!intact)break;
        cursor=page.next_cursor;if(++passes%16==0)vTaskDelay(1);
    }
    delete[] entries;
    intact=intact&&matched&&dropped.load()==drops;
    const auto a=u.result(intact),b=l.result(intact);
    const auto ca=clock_align(boot_id,"",remote_boot,start),cb=clock_align(boot_id,"",remote_boot,stop);
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"boot_id",boot_id);
    ciqdiag::add_u64(o,"c6_boot",remote_boot);ciqdiag::add_u64(o,"start_c6_ms",start);ciqdiag::add_u64(o,"stop_c6_ms",stop);
    cJSON_AddNumberToObject(o,"role_revision",double(revision));cJSON_AddBoolToObject(o,"observed_stream_contiguous",intact);
    ciqdiag::add_u64(o,"first_archive_seq",first_archive);ciqdiag::add_u64(o,"last_archive_seq",last_archive);
    const bool aligned=ca.quality==AlignmentQuality::valid&&cb.quality==AlignmentQuality::valid&&ca.max_s3_ms<cb.min_s3_ms;
    cJSON_AddBoolToObject(o,"receipt_clock_aligned",aligned);
    if(aligned){ciqdiag::add_u64(o,"start_s3_lo",ca.min_s3_ms);ciqdiag::add_u64(o,"start_s3_hi",ca.max_s3_ms);
        ciqdiag::add_u64(o,"stop_s3_lo",cb.min_s3_ms);ciqdiag::add_u64(o,"stop_s3_hi",cb.max_s3_ms);}
    auto channel=[&](const char* name,const Ieee& id,const MeterIntervalResult& r){
        auto* x=cJSON_AddObjectToObject(o,name);if(!x)return;
        char hex[17];ciqdiag::hex(id.data(),8,hex);cJSON_AddStringToObject(x,"ieee_wire",hex);
        cJSON_AddBoolToObject(x,"power_valid",r.power_valid);cJSON_AddBoolToObject(x,"counter_valid",r.counter_valid);
        cJSON_AddBoolToObject(x,"discontinuity",r.discontinuity);cJSON_AddBoolToObject(x,"counter_regression",r.regression);
        if(r.power_valid){cJSON_AddNumberToObject(x,"power_integral_kwh",r.power_kwh);cJSON_AddNumberToObject(x,"max_observed_w",r.max_observed_w);
            cJSON_AddBoolToObject(x,"idle_observed",r.idle_observed);cJSON_AddNumberToObject(x,"observed_direct_starts",r.heating_starts);
            cJSON_AddNumberToObject(x,"observed_direct_stops",r.heating_stops);ciqdiag::add_u64(x,"heating_observed_ms",r.heating_observed_ms);
            ciqdiag::add_u64(x,"ambiguous_ms",r.ambiguous_ms);ciqdiag::add_u64(x,"first_power_seq",r.first_power_seq);ciqdiag::add_u64(x,"last_power_seq",r.last_power_seq);}
        else cJSON_AddNullToObject(x,"power_integral_kwh");
        if(r.counter_valid){cJSON_AddNumberToObject(x,"counter_inner_kwh",r.counter_lo_kwh);cJSON_AddNumberToObject(x,"counter_outer_kwh",r.counter_hi_kwh);
            ciqdiag::add_u64(x,"first_counter_seq",r.first_counter_seq);ciqdiag::add_u64(x,"last_counter_seq",r.last_counter_seq);}
        else {cJSON_AddNullToObject(x,"counter_inner_kwh");cJSON_AddNullToObject(x,"counter_outer_kwh");}
    };
    channel("upper",upper,a);channel("lower",lower,b);
    if(a.power_valid&&b.power_valid)cJSON_AddNumberToObject(o,"combined_power_integral_kwh",a.power_kwh+b.power_kwh);
    else cJSON_AddNullToObject(o,"combined_power_integral_kwh");
    if(a.counter_valid&&b.counter_valid){cJSON_AddNumberToObject(o,"combined_counter_inner_kwh",a.counter_lo_kwh+b.counter_lo_kwh);
        cJSON_AddNumberToObject(o,"combined_counter_outer_kwh",a.counter_hi_kwh+b.counter_hi_kwh);}
    else {cJSON_AddNullToObject(o,"combined_counter_inner_kwh");cJSON_AddNullToObject(o,"combined_counter_outer_kwh");}
    cJSON_AddBoolToObject(o,"both_observed_idle",a.power_valid&&b.power_valid&&a.idle_observed&&b.idle_observed);
    cJSON_AddNullToObject(o,"verified_heat_input_kwh");cJSON_AddNullToObject(o,"net_cylinder_energy_kwh");
    status=200;return o;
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
