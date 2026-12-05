#include "thermal_analysis.hpp"
#include "tap_raw_archive.hpp"
#include "tap_event_store.hpp"
#include "clock_archive.hpp"
#include "archive_runtime.hpp"
#include "diagnostics.hpp"
#include <cstring>
#include <cmath>
namespace ciq {
namespace {
bool hex(const cJSON* x,uint8_t* out,size_t n){
    if(!cJSON_IsString(x)||std::strlen(x->valuestring)!=2*n)return false;
    auto nib=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    for(size_t i=0;i<n;++i){int a=nib(x->valuestring[i*2]),b=nib(x->valuestring[i*2+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}
    return true;
}
bool u64(const cJSON* x,uint64_t& v){
    if(!cJSON_IsString(x)||!x->valuestring[0])return false;
    uint64_t n=0;for(const char* p=x->valuestring;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
    v=n;return n!=0;
}
bool temperature(const cJSON* x,double& c){if(!cJSON_IsNumber(x)||!std::isfinite(x->valuedouble)||x->valuedouble< -55||x->valuedouble>125)return false;c=x->valuedouble;return true;}
cJSON* error(int& status,int code,const char* message){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",message);return o;}
}
cJSON* thermal_analysis(const cJSON* body,int& status){
    const char* keys[]={"ieee_wire","rom","leaf_boot","event_id","path","threshold_c","ambient_c"};
    unsigned seen=0;
    if(!cJSON_IsObject(body))return error(status,400,"invalid analysis request");
    for(auto* j=body->child;j;j=j->next){unsigned k=0;while(k<7&&(!j->string||std::strcmp(j->string,keys[k])))++k;
        if(k==7||(seen&(1u<<k)))return error(status,400,"unknown or duplicate field");
        seen|=1u<<k;
    }
    if(seen!=127)return error(status,400,"missing field");
    auto get=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(body,k);};
    Ieee ieee{};tapiq::SampleRom rom{};uint64_t boot=0,event=0,start=0,stop=0;double threshold=0,ambient=NAN;
    auto* p=get("path");auto* amb=get("ambient_c");
    if(!hex(get("ieee_wire"),ieee.data(),8)||!valid_ieee(ieee)||!hex(get("rom"),rom.data(),8)||!tapiq::wire_rom_valid(rom)||
       !u64(get("leaf_boot"),boot)||!u64(get("event_id"),event)||!cJSON_IsNumber(p)||(p->valuedouble!=0&&p->valuedouble!=1)||
       !temperature(get("threshold_c"),threshold)||(!cJSON_IsNull(amb)&&!temperature(amb,ambient)))return error(status,400,"invalid analysis parameters");
    if(!tap_event_completed(ieee,boot,event,start,stop))return error(status,409,"event incomplete or invalidated");
    const auto r=tap_thermal_scan(ieee,rom,boot,start,stop,static_cast<OutletPath>(p->valueint),threshold,ambient);
    if(!r.available)return error(status,503,"raw archive unavailable");
    if(!tap_event_completed(ieee,boot,event,start,stop))return error(status,409,"event invalidated");
    const auto info=archive_info();
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddStringToObject(o,"boot_id",info.boot_id);
    cJSON_AddStringToObject(o,"ieee_wire",get("ieee_wire")->valuestring);cJSON_AddStringToObject(o,"rom",get("rom")->valuestring);
    ciqdiag::add_u64(o,"leaf_boot",boot);ciqdiag::add_u64(o,"event_id",event);ciqdiag::add_u64(o,"start_leaf_ms",start);ciqdiag::add_u64(o,"stop_leaf_ms",stop);
    cJSON_AddNumberToObject(o,"threshold_c",threshold);cJSON_AddBoolToObject(o,"complete_scan",r.complete_scan);
    ciqdiag::add_u64(o,"archive_oldest",r.oldest);ciqdiag::add_u64(o,"archive_newest",r.newest);ciqdiag::add_u64(o,"matched_batches",r.matched);
    auto* a=cJSON_AddObjectToObject(o,"arrival");auto* c=cJSON_AddObjectToObject(o,"cooling");if(!a||!c){cJSON_Delete(o);return nullptr;}
    cJSON_AddStringToObject(a,"quality",thermal_quality(r.arrival.quality));
    if(std::isfinite(r.arrival.initial_c)){cJSON_AddNumberToObject(a,"initial_c",r.arrival.initial_c);ciqdiag::add_u64(a,"initial_leaf_ms",r.arrival.initial_ms);}
    if(r.arrival.quality==ThermalQuality::valid){
        ciqdiag::add_u64(a,"lower_leaf_ms",r.arrival.lower_ms);ciqdiag::add_u64(a,"upper_leaf_ms",r.arrival.upper_ms);ciqdiag::add_u64(a,"candidate_leaf_ms",r.arrival.estimate_ms);
        ciqdiag::add_u64(a,"first_sample_seq",r.arrival.first_seq);ciqdiag::add_u64(a,"last_sample_seq",r.arrival.last_seq);
        const auto lo=clock_align(info.boot_id,get("ieee_wire")->valuestring,boot,r.arrival.lower_ms);
        const auto hi=clock_align(info.boot_id,get("ieee_wire")->valuestring,boot,r.arrival.upper_ms);
        const bool aligned=lo.quality==AlignmentQuality::valid&&hi.quality==AlignmentQuality::valid&&lo.min_s3_ms<=hi.max_s3_ms;
        cJSON_AddBoolToObject(a,"aligned",aligned);
        if(aligned){ciqdiag::add_u64(a,"lower_s3_ms",lo.min_s3_ms);ciqdiag::add_u64(a,"upper_s3_ms",hi.max_s3_ms);}
    }
    cJSON_AddStringToObject(c,"quality",thermal_quality(r.cooling.quality));cJSON_AddNumberToObject(c,"count",r.cooling.count);
    if(std::isfinite(ambient))cJSON_AddNumberToObject(c,"ambient_c_operator",ambient);else cJSON_AddNullToObject(c,"ambient_c_operator");
    if(r.cooling.count){ciqdiag::add_u64(c,"first_leaf_ms",r.cooling.first_ms);ciqdiag::add_u64(c,"last_leaf_ms",r.cooling.last_ms);
        ciqdiag::add_u64(c,"first_sample_seq",r.cooling.first_seq);ciqdiag::add_u64(c,"last_sample_seq",r.cooling.last_seq);
        cJSON_AddNumberToObject(c,"start_c",r.cooling.start_c);cJSON_AddNumberToObject(c,"end_c",r.cooling.end_c);}
    if(r.cooling.quality==ThermalQuality::valid){cJSON_AddNumberToObject(c,"tau_s",r.cooling.tau_s);cJSON_AddNumberToObject(c,"r2",r.cooling.r2);}
    cJSON_AddStringToObject(o,"provenance","raw_pipe_sensor_candidate");status=200;return o;
}
}
