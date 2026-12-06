#include "telemetry_spool.hpp"
#include "diagnostics.hpp"
#include "esp_partition.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <atomic>
#include <new>
namespace ciq {
namespace {
constexpr unsigned sectors=1536;
const esp_partition_t* part=nullptr;
SemaphoreHandle_t mutex=nullptr;
QueueHandle_t queue=nullptr;
std::atomic<bool> ready{false};
std::atomic<uint32_t> drops{0};
uint8_t boot[16]{},firmware[32]{};
std::array<SectorState,sectors> states{};
unsigned next_slot=0,valid_count=0,torn_count=0;
uint64_t committed_records=0;
esp_err_t last_error=ESP_ERR_INVALID_STATE;
SegmentBuilder* builder=nullptr;
SpoolSector* verify=nullptr;
bool read(unsigned slot,SpoolSector& b){return esp_partition_read(part,size_t(slot)*spool_sector_size,b.data(),b.size())==ESP_OK;}
bool flush(){
    if(!builder->count())return true;
    xSemaphoreTake(mutex,portMAX_DELAY);
    const unsigned count=builder->count();
    if(next_slot>=sectors){ready=false;drops.fetch_add(count);xSemaphoreGive(mutex);return false;}
    const unsigned slot=next_slot++;
    const auto& image=builder->finish(drops.load());
    const size_t offset=size_t(slot)*spool_sector_size;
    // Never erase or write any sector that was not observed completely erased.
    esp_err_t e=ESP_ERR_INVALID_STATE;
    if(states[slot]==SectorState::empty&&read(slot,*verify)&&inspect_sector(*verify,slot)==SectorState::empty){
        e=esp_partition_write(part,offset,image.data(),spool_commit_offset);
        if(e==ESP_OK&&(!read(slot,*verify)||!std::equal(image.begin(),image.begin()+spool_commit_offset,verify->begin())||
           spool_get(verify->data()+spool_commit_offset,4)!=0xffffffffu))e=ESP_ERR_INVALID_CRC;
        if(e==ESP_OK)e=esp_partition_write(part,offset+spool_commit_offset,image.data()+spool_commit_offset,4);
        if(e==ESP_OK&&(!read(slot,*verify)||inspect_sector(*verify,slot)!=SectorState::valid||*verify!=image))e=ESP_ERR_INVALID_CRC;
    }
    if(e==ESP_OK){states[slot]=SectorState::valid;++valid_count;committed_records+=count;}
    else {states[slot]=SectorState::torn;++torn_count;drops.fetch_add(count);last_error=e;ready=false;}
    if(next_slot>=sectors)ready=false;
    const bool ok=e==ESP_OK&&next_slot<sectors;
    xSemaphoreGive(mutex);return ok;
}
void worker(void*){
    builder->start(boot,firmware,next_slot);
    int64_t started=0;
    for(;;){
        SpoolItem item;
        const bool received=xQueueReceive(queue,&item,pdMS_TO_TICKS(250)+1)==pdTRUE;
        if(!ready.load()){if(received)++drops;continue;}
        if(received){
            if(!builder->count())started=esp_timer_get_time();
            if(!builder->append(item)){
                if(!flush()){++drops;continue;}
                builder->start(boot,firmware,next_slot);started=esp_timer_get_time();
                if(!builder->append(item)){++drops;continue;}
            }
        }
        if(builder->count()&&esp_timer_get_time()-started>=30000000){
            if(flush())builder->start(boot,firmware,next_slot);
        }
    }
}
}
void spool_init(const char* id){
    if(mutex)return;
    mutex=xSemaphoreCreateMutex();if(!mutex)return;
    if(!id||std::strlen(id)!=32)return;
    auto nib=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    for(unsigned i=0;i<16;++i){int a=nib(id[2*i]),b=nib(id[2*i+1]);if(a<0||b<0)return;boot[i]=uint8_t(a*16+b);}
    part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,static_cast<esp_partition_subtype_t>(0x40),"iq_spool");
    if(!part||part->address!=0x910000||part->size!=sectors*spool_sector_size||part->encrypted){last_error=ESP_ERR_INVALID_SIZE;return;}
    const auto* desc=esp_app_get_description();if(!desc)return;
    std::copy_n(desc->app_elf_sha256,32,firmware);
    verify=new(std::nothrow) SpoolSector;builder=new(std::nothrow) SegmentBuilder;
    if(!verify||!builder){last_error=ESP_ERR_NO_MEM;return;}
    for(unsigned i=0;i<sectors;++i){
        if(!read(i,*verify)){last_error=ESP_FAIL;return;}
        states[i]=inspect_sector(*verify,i);
        if(states[i]!=SectorState::empty)next_slot=i+1;
        if(states[i]==SectorState::valid){++valid_count;committed_records+=spool_get(verify->data()+62,2);}
        else if(states[i]==SectorState::torn)++torn_count;
        if(i%32==31)vTaskDelay(1);
    }
    last_error=ESP_OK;
    if(next_slot>=sectors)return;
    queue=xQueueCreate(128,sizeof(SpoolItem));if(!queue){last_error=ESP_ERR_NO_MEM;return;}
    ready=true;
    if(xTaskCreate(worker,"iq_spool",4096,nullptr,2,nullptr)!=pdPASS){ready=false;last_error=ESP_ERR_NO_MEM;vQueueDelete(queue);queue=nullptr;}
}
void spool_offer(const SpoolItem& item){
    if(!ready.load()||!queue||!spool_item_valid(item.stream,item.seq,item.size)||xQueueSend(queue,&item,0)!=pdTRUE)++drops;
}
cJSON* spool_status(){
    if(!mutex)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    auto* o=cJSON_CreateObject();
    if(o){
        cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"writable",ready.load());
        cJSON_AddStringToObject(o,"error",esp_err_to_name(last_error));cJSON_AddNumberToObject(o,"sector_bytes",spool_sector_size);
        cJSON_AddNumberToObject(o,"slots",sectors);cJSON_AddNumberToObject(o,"next_slot",next_slot);
        cJSON_AddNumberToObject(o,"valid_slots",valid_count);cJSON_AddNumberToObject(o,"torn_slots",torn_count);
        cJSON_AddNumberToObject(o,"remaining_append_slots",sectors-next_slot);ciqdiag::add_u64(o,"committed_records",committed_records);
        ciqdiag::add_u64(o,"boot_offer_or_write_drops",drops.load());cJSON_AddNumberToObject(o,"queued",queue?uxQueueMessagesWaiting(queue):0);
        cJSON_AddBoolToObject(o,"reclamation_enabled",false);
    }
    xSemaphoreGive(mutex);return o;
}
cJSON* spool_segment(unsigned slot,int& status){
    status=503;if(!mutex||!part||slot>=sectors)return nullptr;
    auto* b=new(std::nothrow) SpoolSector;if(!b)return nullptr;
    xSemaphoreTake(mutex,portMAX_DELAY);
    const bool ok=read(slot,*b);const auto state=ok?inspect_sector(*b,slot):SectorState::torn;
    xSemaphoreGive(mutex);
    auto* o=cJSON_CreateObject();if(!o){delete b;return nullptr;}
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddNumberToObject(o,"slot",slot);
    if(!ok){cJSON_AddStringToObject(o,"state","read_error");delete b;return o;}
    cJSON_AddStringToObject(o,"state",state==SectorState::valid?"valid":state==SectorState::empty?"empty":"torn");
    if(state==SectorState::valid){
        auto* hex=new(std::nothrow) char[spool_sector_size*2+1];if(!hex){delete b;cJSON_Delete(o);return nullptr;}
        ciqdiag::hex(b->data(),b->size(),hex);
        const bool added=cJSON_AddStringToObject(o,"sector",hex)!=nullptr;delete[] hex;
        if(!added){delete b;cJSON_Delete(o);return nullptr;}
    }
    delete b;status=200;return o;
}
}
