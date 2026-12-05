#include "tap_event_store.hpp"
#include "tap_event_ledger.hpp"
#include "../uart_bridge.h"
#include "nvs.h"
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
constexpr size_t reserve_entries=80;
TapEventLedger ledger;
SemaphoreHandle_t mutex=nullptr;
QueueHandle_t queue=nullptr;
bool storage_ok=false;
esp_err_t storage_error=ESP_ERR_INVALID_STATE;
std::atomic<uint32_t> queue_drops{0};
uint32_t duplicates=0,rejected=0;
void key_for(size_t i,char (&key)[12]){std::snprintf(key,sizeof(key),"e%03u",unsigned(i));}
esp_err_t load(){
    nvs_handle_t h;auto e=nvs_open(ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    bool gap=false;
    for(size_t i=0;i<TapEventLedger::capacity;++i){
        char key[12];key_for(i,key);TapEventBytes b{};size_t len=b.size();
        e=nvs_get_blob(h,key,b.data(),&len);
        if(e==ESP_ERR_NVS_NOT_FOUND){gap=true;continue;}
        if(e!=ESP_OK){nvs_close(h);return e;}
        TapEventRecord r;
        if(gap||!decode_tap_record(b.data(),len,r)||!ledger.append_committed(r)){
            nvs_close(h);return ESP_ERR_INVALID_CRC;
        }
    }
    nvs_close(h);return ESP_OK;
}
esp_err_t persist(const TapEventRecord& r){
    nvs_stats_t stats{};auto e=nvs_get_stats(nullptr,&stats);
    if(e!=ESP_OK)return e;
    // Advisory guard, not a reservation: concurrent writers may still consume space.
    if(stats.free_entries<reserve_entries+8)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    nvs_handle_t h;e=nvs_open(ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    char key[12];key_for(ledger.count(),key);const auto b=encode_tap_record(r);
    e=nvs_set_blob(h,key,b.data(),b.size());if(e==ESP_OK)e=nvs_commit(h);nvs_close(h);return e;
}
void worker(void*){
    for(;;){
        TapEventRecord r;if(xQueueReceive(queue,&r,portMAX_DELAY)!=pdTRUE)continue;
        bool ack=false;
        xSemaphoreTake(mutex,portMAX_DELAY);
        if(storage_ok){
            const auto decision=ledger.check(r);
            if(decision==TapAccept::duplicate){++duplicates;ack=true;}
            else if(decision==TapAccept::fresh){
                const auto e=persist(r);
                if(e==ESP_OK&&ledger.append_committed(r))ack=true;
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
    cJSON_AddNumberToObject(o,"count",ledger.count());cJSON_AddNumberToObject(o,"capacity",TapEventLedger::capacity);
    cJSON_AddNumberToObject(o,"duplicates",duplicates);cJSON_AddNumberToObject(o,"rejected",rejected);
    cJSON_AddNumberToObject(o,"queue_drops",queue_drops.load());
    cJSON_AddBoolToObject(o,"full",ledger.count()==TapEventLedger::capacity);
    nvs_stats_t stats{};if(nvs_get_stats(nullptr,&stats)==ESP_OK)cJSON_AddNumberToObject(o,"nvs_free_entries",stats.free_entries);
    else cJSON_AddNullToObject(o,"nvs_free_entries");
    return o;
}
}
void tap_event_init(){
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    storage_error=load();storage_ok=storage_error==ESP_OK;
    queue=xQueueCreate(8,sizeof(TapEventRecord));
    if(!queue||xTaskCreate(worker,"tap_event",4096,nullptr,3,nullptr)!=pdPASS){
        storage_ok=false;storage_error=ESP_ERR_NO_MEM;queue=nullptr;
    }
    ESP_LOGI(tag,"Ledger restored: %u records, status %s",unsigned(ledger.count()),esp_err_to_name(storage_error));
}
void tap_event_enqueue(const char* frame){
    TapEventRecord r;
    if(!queue||!parse_tap_record(frame,r)||xQueueSend(queue,&r,0)!=pdTRUE)++queue_drops;
}
cJSON* tap_event_status(){
    if(!mutex)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);auto* o=status_locked();xSemaphoreGive(mutex);return o;
}
cJSON* tap_event_page(unsigned after,unsigned limit){
    if(!mutex||!limit||limit>16)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    auto* o=status_locked();
    if(o){
        cJSON_AddBoolToObject(o,"cursor_valid",after<=ledger.count());
        auto* rows=cJSON_AddArrayToObject(o,"records");unsigned next=after;
        if(rows&&after<=ledger.count())for(unsigned i=after;i<ledger.count()&&i-after<limit;++i){
            auto* row=cJSON_CreateObject();if(!row)break;
            char hex[103];tap_record_hex(*ledger.at(i),hex);
            if(!cJSON_AddNumberToObject(row,"seq",i+1)||!cJSON_AddStringToObject(row,"frame",hex)||!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);break;}
            next=i+1;
        }
        cJSON_AddNumberToObject(o,"next_cursor",next);cJSON_AddBoolToObject(o,"more",next<ledger.count());
    }
    xSemaphoreGive(mutex);return o;
}
}
