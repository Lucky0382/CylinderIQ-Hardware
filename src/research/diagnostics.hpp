#pragma once
#include "boot_history.hpp"
#include "esp_err.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "cJSON.h"
#include <cstdio>
#include <cstdlib>

namespace ciqdiag {
inline History history;
inline esp_err_t history_error=ESP_ERR_INVALID_STATE;
inline bool initialized=false;
inline uint8_t boot_slot(const esp_partition_t* p){
    if(!p)return 255;
    if(p->subtype==ESP_PARTITION_SUBTYPE_APP_OTA_0)return 0;
    if(p->subtype==ESP_PARTITION_SUBTYPE_APP_OTA_1)return 1;
    return 255;
}
inline uint8_t boot_state(const esp_partition_t* p){
    esp_ota_img_states_t s{};
    return p&&esp_ota_get_state_partition(p,&s)==ESP_OK?static_cast<uint8_t>(s):255;
}
inline esp_err_t init(){
    if(initialized)return history_error;
    initialized=true;
    nvs_handle_t handle;
    auto e=nvs_open("ciq_diag",NVS_READWRITE,&handle);
    if(e!=ESP_OK)return history_error=e;
    Image image{};size_t n=image.size();History loaded;
    e=nvs_get_blob(handle,"boots_v1",image.data(),&n);
    if(e==ESP_ERR_NVS_NOT_FOUND)e=ESP_OK;
    else if(e==ESP_OK&&!decode(image.data(),n,loaded))e=ESP_ERR_INVALID_CRC;
    if(e==ESP_OK){
        const auto* run=esp_ota_get_running_partition();
        if(!loaded.append(uint32_t(esp_reset_reason()),boot_slot(run),boot_state(run))||!encode(loaded,image))
            e=ESP_ERR_INVALID_STATE;
    }
    if(e==ESP_OK)e=nvs_set_blob(handle,"boots_v1",image.data(),image.size());
    if(e==ESP_OK)e=nvs_commit(handle);
    nvs_close(handle);
    if(e==ESP_OK)history=loaded;
    else ESP_LOGE("ciq_diag","Boot history not updated: %s; no automatic erase",esp_err_to_name(e));
    history_error=e;return e;
}
inline void add_u64(cJSON* o,const char* key,uint64_t v){
    char s[24];snprintf(s,sizeof(s),"%llu",static_cast<unsigned long long>(v));cJSON_AddStringToObject(o,key,s);
}
inline void hex(const uint8_t* p,size_t n,char* out){
    constexpr char digits[]="0123456789abcdef";
    for(size_t i=0;i<n;++i){out[i*2]=digits[p[i]>>4];out[i*2+1]=digits[p[i]&15];}
    out[n*2]=0;
}
inline void add_partition(cJSON* o,const char* key,const esp_partition_t* p){
    if(!p){cJSON_AddNullToObject(o,key);return;}
    auto* x=cJSON_AddObjectToObject(o,key);if(!x)return;
    cJSON_AddStringToObject(x,"label",p->label);
    cJSON_AddNumberToObject(x,"address",p->address);
    cJSON_AddNumberToObject(x,"size",p->size);
    const auto state=boot_state(p);
    if(state==255)cJSON_AddNullToObject(x,"ota_state");else cJSON_AddNumberToObject(x,"ota_state",state);
}
inline cJSON* snapshot(const char* target,bool include_history){
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"schema",1);cJSON_AddStringToObject(o,"target",target);
    add_u64(o,"uptime_ms",uint64_t(esp_timer_get_time()/1000));
    cJSON_AddNumberToObject(o,"reset_reason",esp_reset_reason());
    cJSON_AddBoolToObject(o,"boot_history_ok",history_error==ESP_OK);
    cJSON_AddStringToObject(o,"boot_history_error",esp_err_to_name(history_error));
    if(history_error==ESP_OK)add_u64(o,"boot_sequence",history.total);
    else cJSON_AddNullToObject(o,"boot_sequence");
    cJSON_AddNumberToObject(o,"heap_free",esp_get_free_heap_size());
    cJSON_AddNumberToObject(o,"heap_min",esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(o,"internal_free",heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(o,"internal_largest",heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(o,"psram_total",heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(o,"psram_free",heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    const auto* run=esp_ota_get_running_partition();
    add_partition(o,"running",run);add_partition(o,"selected",esp_ota_get_boot_partition());
    add_partition(o,"next",esp_ota_get_next_update_partition(nullptr));
    cJSON_AddBoolToObject(o,"rollback_possible",esp_ota_check_rollback_is_possible());
    esp_app_desc_t desc{};
    if(run&&esp_ota_get_partition_description(run,&desc)==ESP_OK){
        char sha[65];hex(desc.app_elf_sha256,sizeof(desc.app_elf_sha256),sha);
        cJSON_AddStringToObject(o,"elf_sha256",sha);
        cJSON_AddStringToObject(o,"project",desc.project_name);
        cJSON_AddStringToObject(o,"version",desc.version);
        cJSON_AddStringToObject(o,"idf_version",desc.idf_ver);
    }
    if(include_history){
        if(history_error!=ESP_OK)cJSON_AddNullToObject(o,"history");
        else{
            auto* arr=cJSON_AddArrayToObject(o,"history");
            if(arr)for(size_t i=0;i<history.count;++i){
                auto* e=cJSON_CreateObject();if(!e)break;
                const auto& b=history.entries[i];add_u64(e,"sequence",b.sequence);
                cJSON_AddNumberToObject(e,"reset_reason",b.reset_reason);
                if(b.slot==255)cJSON_AddNullToObject(e,"slot");else cJSON_AddNumberToObject(e,"slot",b.slot);
                if(b.state==255)cJSON_AddNullToObject(e,"ota_state");else cJSON_AddNumberToObject(e,"ota_state",b.state);
                cJSON_AddItemToArray(arr,e);
            }
        }
    }
    return o;
}
}
