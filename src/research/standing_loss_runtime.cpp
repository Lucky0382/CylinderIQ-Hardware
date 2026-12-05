#include "standing_loss_runtime.hpp"
#include "standing_loss.hpp"
#include "meter_archive.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <memory>
#include <new>
#include <cstring>
namespace ciq {
cJSON* standing_loss_request(const cJSON* body,int& status){
    auto error=[&](int code,const char* message){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",message);return o;};
    // Reuse the exact validated meter interval request and its evidence, not
    // client assertions of power or flow inactivity.
    int meter_status=503;
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> meter(meter_interval_request(body,meter_status),&cJSON_Delete);
    if(!meter)return error(503,"meter analysis unavailable");
    if(meter_status!=200){status=meter_status;return meter.release();}
    auto field=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(meter.get(),k);};
    auto number=[&](const char* k,uint64_t& out){auto* x=field(k);if(!cJSON_IsString(x)||!x->valuestring[0])return false;
        uint64_t n=0;for(const char* p=x->valuestring;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
        out=n;return true;};
    uint64_t a=0,b=0,c=0,d=0;
    auto* boot=field("boot_id");
    if(!cJSON_IsString(boot)||!cJSON_IsTrue(field("observed_stream_contiguous"))||!cJSON_IsTrue(field("receipt_clock_aligned"))||
       !number("start_s3_lo",a)||!number("start_s3_hi",b)||!number("stop_s3_lo",c)||!number("stop_s3_hi",d)||
       a>b||b>=c||c>d||c-b<standing_min_ms)return error(409,"insufficient aligned idle window");
    auto* outer=field("combined_counter_outer_kwh");
    if(!cJSON_IsTrue(field("both_observed_idle"))||!cJSON_IsNumber(outer)||outer->valuedouble!=0)
        return error(409,"both idle power and unchanged enclosing energy counters required");
    const auto initial=archive_info();
    if(!initial.available||!initial.oldest||std::strcmp(initial.boot_id,boot->valuestring))return error(409,"original model archive unavailable");
    auto* rows=new(std::nothrow) ArchiveRing::Entry[16];if(!rows)return error(503,"allocation failed");
    StandingObservation observation(a,b,c,d);
    uint64_t cursor=initial.oldest-1;unsigned passes=0;bool intact=true;
    while(cursor<initial.newest){
        ArchiveInfo info{};ArchiveRing::Page p{};
        if(archive_read(initial.boot_id,cursor,rows,16,info,p)!=ArchiveRead::ok||p.lost||!p.count||info.dropped!=initial.dropped){intact=false;break;}
        for(size_t i=0;i<p.count&&rows[i].seq<=initial.newest;++i)observation.add(rows[i].seq,rows[i].value);
        cursor=p.next_cursor;if(++passes%16==0)vTaskDelay(1);
    }
    delete[] rows;
    if(!intact||archive_info().dropped!=initial.dropped)return error(409,"archive scan interrupted");
    const auto r=observation.result();
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"quality",standing_quality(r.quality));
    cJSON_AddStringToObject(o,"boot_id",initial.boot_id);cJSON_AddBoolToObject(o,"meter_idle_evidence",true);
    cJSON_AddItemToObject(o,"meter_interval",meter.release());
    cJSON_AddNullToObject(o,"actual_standing_loss_kwh");cJSON_AddNullToObject(o,"net_cylinder_energy_kwh");
    if(r.quality==StandingQuality::observed){
        ciqdiag::add_u64(o,"first_model_seq",r.first_seq);ciqdiag::add_u64(o,"last_model_seq",r.last_seq);
        ciqdiag::add_u64(o,"first_sample_ms",r.first_ms);ciqdiag::add_u64(o,"last_sample_ms",r.last_ms);
        cJSON_AddNumberToObject(o,"samples",r.samples);cJSON_AddNumberToObject(o,"capacity_l",r.first.capacity_l);
        auto* pipes=cJSON_AddArrayToObject(o,"pipe_temperatures");auto* targets=cJSON_AddArrayToObject(o,"targets");
        if(!pipes||!targets){cJSON_Delete(o);return nullptr;}
        const char* names[]={"hot_outlet","cylinder_inlet","mains"};
        for(unsigned i=0;i<3;++i){auto* x=cJSON_CreateObject();if(!x||!cJSON_AddItemToArray(pipes,x)){cJSON_Delete(x);cJSON_Delete(o);return nullptr;}
            cJSON_AddStringToObject(x,"role",names[i]);cJSON_AddNumberToObject(x,"before_c",r.first.temperature_c[i]);cJSON_AddNumberToObject(x,"after_c",r.last.temperature_c[i]);}
        cJSON_AddNumberToObject(o,"ha_35_before_l",r.first.reference_35c_l);cJSON_AddNumberToObject(o,"ha_35_after_l",r.last.reference_35c_l);
        for(unsigned i=0;i<comparison_count;++i){auto* x=cJSON_CreateObject();if(!x||!cJSON_AddItemToArray(targets,x)){cJSON_Delete(x);cJSON_Delete(o);return nullptr;}
            cJSON_AddNumberToObject(x,"target_c",comparison_targets[i]);
            cJSON_AddNumberToObject(x,"raw_before_l",r.first.comparison_raw_l[i]);cJSON_AddNumberToObject(x,"raw_after_l",r.last.comparison_raw_l[i]);
            cJSON_AddNumberToObject(x,"gated_before_l",r.first.comparison_gated_l[i]);cJSON_AddNumberToObject(x,"gated_after_l",r.last.comparison_gated_l[i]);
            cJSON_AddNumberToObject(x,"apparent_gated_loss_l",double(r.first.comparison_gated_l[i])-r.last.comparison_gated_l[i]);}
    }
    status=200;return o;
}
}
