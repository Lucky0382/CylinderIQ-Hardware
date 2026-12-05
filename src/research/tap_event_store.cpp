#include "tap_event_store.hpp"
#include "tap_event_ledger.hpp"
#include "../uart_bridge.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include <new>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <cstdio>
#include <atomic>
namespace ciq {
namespace {
constexpr const char* tag="tap_events",*ns="ciq_tap_events";
constexpr size_t reserve_entries=256;
constexpr const char* partition="iq_events";
char ledger_id[33]{};
bool legacy_present=false;
TapEventLedger* ledger=nullptr;
SemaphoreHandle_t mutex=nullptr;
QueueHandle_t queue=nullptr;
bool storage_ok=false;
esp_err_t storage_error=ESP_ERR_INVALID_STATE;
std::atomic<uint32_t> queue_drops{0};
uint32_t duplicates=0,rejected=0;
void key_for(size_t i,char (&key)[12]){std::snprintf(key,sizeof(key),"e%03u",unsigned(i));}
esp_err_t load(){
    nvs_handle_t old;
    auto e=nvs_open(ns,NVS_READONLY,&old);
    if(e==ESP_OK){
        size_t used=0;e=nvs_get_used_entry_count(old,&used);nvs_close(old);
        if(e!=ESP_OK)return e;
        if(used){legacy_present=true;return ESP_ERR_INVALID_STATE;}
    } else if(e!=ESP_ERR_NVS_NOT_FOUND)return e;
    const auto* part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,partition);
    if(!part||part->address!=0x810000||part->size!=0x100000)return ESP_ERR_INVALID_STATE;
    e=nvs_flash_init_partition(partition);if(e!=ESP_OK)return e;
    nvs_handle_t h;e=nvs_open_from_partition(partition,ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    size_t id_len=sizeof(ledger_id);
    e=nvs_get_str(h,"ledger_id",ledger_id,&id_len);
    const bool new_id=e==ESP_ERR_NVS_NOT_FOUND;
    if(!new_id){
        if(e!=ESP_OK||id_len!=sizeof(ledger_id)||std::strlen(ledger_id)!=32){ledger_id[0]=0;nvs_close(h);return ESP_ERR_INVALID_CRC;}
        for(size_t i=0;i<32;++i)if(!((ledger_id[i]>='0'&&ledger_id[i]<='9')||(ledger_id[i]>='a'&&ledger_id[i]<='f'))){ledger_id[0]=0;nvs_close(h);return ESP_ERR_INVALID_CRC;}
    }
    bool gap=false;
    for(size_t i=0;i<TapEventLedger::capacity;++i){
        if(i%32==0)vTaskDelay(1);
        char key[12];key_for(i,key);TapEventBytes b{};size_t len=b.size();
        e=nvs_get_blob(h,key,b.data(),&len);
        if(e==ESP_ERR_NVS_NOT_FOUND){gap=true;continue;}
        if(e!=ESP_OK){nvs_close(h);return e;}
        TapEventRecord r;
        if(new_id||gap||!decode_tap_record(b.data(),len,r)||!ledger->append_committed(r)){
            nvs_close(h);return ESP_ERR_INVALID_CRC;
        }
    }
    if(new_id){
        uint8_t random[16];esp_fill_random(random,sizeof(random));
        for(size_t i=0;i<sizeof(random);++i)std::snprintf(ledger_id+i*2,3,"%02x",unsigned(random[i]));
        e=nvs_set_str(h,"ledger_id",ledger_id);if(e==ESP_OK)e=nvs_commit(h);
        if(e!=ESP_OK){ledger_id[0]=0;nvs_close(h);return e;}
    }
    nvs_close(h);return ESP_OK;
}
esp_err_t persist(const TapEventRecord& r){
    nvs_stats_t stats{};auto e=nvs_get_stats(partition,&stats);
    if(e!=ESP_OK)return e;
    // Dedicated partition reserve for NVS housekeeping.
    if(stats.free_entries<reserve_entries+8)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    nvs_handle_t h;e=nvs_open_from_partition(partition,ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    char key[12];key_for(ledger->count(),key);const auto b=encode_tap_record(r);
    e=nvs_set_blob(h,key,b.data(),b.size());if(e==ESP_OK)e=nvs_commit(h);nvs_close(h);return e;
}
void worker(void*){
    for(;;){
        TapEventRecord r;if(xQueueReceive(queue,&r,portMAX_DELAY)!=pdTRUE)continue;
        bool ack=false;
        xSemaphoreTake(mutex,portMAX_DELAY);
        if(storage_ok){
            const auto decision=ledger->check(r);
            if(decision==TapAccept::duplicate){++duplicates;ack=true;}
            else if(decision==TapAccept::fresh){
                const auto e=persist(r);
                if(e==ESP_OK&&ledger->append_committed(r))ack=true;
                else {storage_ok=false;storage_error=e==ESP_OK?ESP_ERR_INVALID_STATE:e;ESP_LOGE(tag,"Ledger locked: %s",esp_err_to_name(storage_error));}
            } else ++rejected;
        } else ++rejected;
        xSemaphoreGive(mutex);
        if(ack){
            char hex[103],line[160];tap_record_hex(r,hex);
            std::snprintf(line,sizeof(line),"{\"type\":\"tap_event_ack_v1\",\"frame\":\"%s\"}",hex);
            uart_bridge_send(line);
        }
    }
}
cJSON* status_locked(){
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"storage_ok",storage_ok);
    cJSON_AddStringToObject(o,"storage_error",esp_err_to_name(storage_error));
    cJSON_AddStringToObject(o,"partition",partition);
    cJSON_AddBoolToObject(o,"legacy_present",legacy_present);
    if(ledger_id[0])cJSON_AddStringToObject(o,"ledger_id",ledger_id);else cJSON_AddNullToObject(o,"ledger_id");
    cJSON_AddNumberToObject(o,"index_bytes",ledger?sizeof(TapEventLedger):0);
    cJSON_AddNumberToObject(o,"count",ledger?ledger->count():0);cJSON_AddNumberToObject(o,"capacity",TapEventLedger::capacity);
    cJSON_AddNumberToObject(o,"duplicates",duplicates);cJSON_AddNumberToObject(o,"rejected",rejected);
    cJSON_AddNumberToObject(o,"queue_drops",queue_drops.load());
    cJSON_AddBoolToObject(o,"full",ledger&&ledger->count()==TapEventLedger::capacity);
    nvs_stats_t stats{};if(nvs_get_stats(partition,&stats)==ESP_OK)cJSON_AddNumberToObject(o,"nvs_free_entries",stats.free_entries);
    else cJSON_AddNullToObject(o,"nvs_free_entries");
    return o;
}
}
void tap_event_init(){
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    void* memory=heap_caps_malloc(sizeof(TapEventLedger),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!memory){storage_error=ESP_ERR_NO_MEM;return;}
    ledger=new(memory) TapEventLedger{};
    storage_error=load();storage_ok=storage_error==ESP_OK;
    queue=xQueueCreate(8,sizeof(TapEventRecord));
    if(!queue||xTaskCreate(worker,"tap_event",4096,nullptr,3,nullptr)!=pdPASS){
        storage_ok=false;storage_error=ESP_ERR_NO_MEM;queue=nullptr;
    }
    ESP_LOGI(tag,"Ledger restored: %u records, status %s",unsigned(ledger->count()),esp_err_to_name(storage_error));
}
bool tap_event_completed(const Ieee& ieee,uint64_t boot,uint64_t id,uint64_t& start,uint64_t& stop){
    if(!mutex||!ledger)return false;
    xSemaphoreTake(mutex,portMAX_DELAY);
    bool started=false,completed=false;uint64_t a=0,b=0;
    if(storage_ok)for(size_t i=0;i<ledger->count();++i){
        const auto& r=*ledger->at(i);const auto& k=r.event.key;
        if(r.ieee!=ieee||k.boot!=boot||k.id!=id)continue;
        if(r.event.kind==1){started=true;a=r.event.edge_ms;}
        else if(r.event.kind==2){completed=true;b=r.event.edge_ms;}
        else completed=false;
    }
    xSemaphoreGive(mutex);
    if(!started||!completed||a>=b)return false;
    start=a;stop=b;return true;
}
void tap_event_enqueue(const char* frame){
    TapEventRecord r;
    if(!queue||!parse_tap_record(frame,r)||xQueueSend(queue,&r,0)!=pdTRUE)++queue_drops;
}
cJSON* tap_event_status(){
    if(!mutex)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);auto* o=status_locked();xSemaphoreGive(mutex);return o;
}
cJSON* tap_event_page(const char* id,unsigned after,unsigned limit){
    if(!mutex||!ledger||!limit||limit>16)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    auto* o=status_locked();
    if(o){
        const bool match=ledger_id[0]&&id&&*id&&std::strcmp(id,ledger_id)==0;
        const bool valid=ledger_id[0]&&after<=ledger->count()&&((!id||!*id)?after==0:match);
        cJSON_AddBoolToObject(o,"cursor_valid",valid);
        auto* rows=cJSON_AddArrayToObject(o,"records");unsigned next=after;
        if(rows&&valid)for(unsigned i=after;i<ledger->count()&&i-after<limit;++i){
            auto* row=cJSON_CreateObject();if(!row)break;
            char hex[103];tap_record_hex(*ledger->at(i),hex);
            if(!cJSON_AddNumberToObject(row,"seq",i+1)||!cJSON_AddStringToObject(row,"frame",hex)||!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);break;}
            next=i+1;
        }
        cJSON_AddNumberToObject(o,"next_cursor",next);cJSON_AddBoolToObject(o,"more",next<ledger->count());
    }
    xSemaphoreGive(mutex);return o;
}
}
