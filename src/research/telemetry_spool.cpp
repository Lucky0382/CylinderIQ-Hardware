#include "telemetry_spool.hpp"
#include "spool_auth.hpp"
#include "diagnostics.hpp"
#include "tap_event_store.hpp"
#include "mbedtls/md.h"
#include <memory>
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
StaticQueue_t queue_control{};
uint8_t* queue_storage=nullptr;
constexpr unsigned queue_depth=128;
std::atomic<bool> ready{false};
std::atomic<uint32_t> drops{0};
uint8_t boot[16]{},firmware[32]{};
std::array<SectorState,sectors> states{};
unsigned next_slot=0,valid_count=0,torn_count=0,allocation_cursor=0,free_count=0;
uint64_t reclaimed=0;
bool initialized=false;
uint64_t committed_records=0;
esp_err_t last_error=ESP_ERR_INVALID_STATE;
SegmentBuilder* builder=nullptr;
SpoolSector* verify=nullptr;
bool read(unsigned slot,SpoolSector& b){return esp_partition_read(part,size_t(slot)*spool_sector_size,b.data(),b.size())==ESP_OK;}
bool flush(){
    if(!builder->count())return true;
    xSemaphoreTake(mutex,portMAX_DELAY);
    const unsigned count=builder->count();
    unsigned slot=sectors;
    for(unsigned i=0;i<sectors;++i){const unsigned candidate=(allocation_cursor+i)%sectors;if(states[candidate]==SectorState::empty){slot=candidate;break;}}
    if(slot==sectors){ready=false;drops.fetch_add(count);xSemaphoreGive(mutex);return false;}
    allocation_cursor=(slot+1)%sectors;next_slot=std::max(next_slot,slot+1);
    --free_count;builder->assign_slot(slot);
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
    if(!free_count)ready=false;
    const bool ok=e==ESP_OK;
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
                const bool written=flush();
                builder->start(boot,firmware,0);started=esp_timer_get_time();
                if(!written||!ready.load()){++drops;continue;}
                if(!builder->append(item)){++drops;continue;}
            }
        }
        if(builder->count()&&esp_timer_get_time()-started>=30000000){
            flush();builder->start(boot,firmware,0);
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
        else ++free_count;
        if(i%32==31)vTaskDelay(1);
    }
    last_error=ESP_OK;
    allocation_cursor=next_slot%sectors;
    // Task-only queue; no ISR or cache-disabled code accesses its payload.
    // Keep control block and worker stack internal, payload slots in PSRAM.
    queue_storage=static_cast<uint8_t*>(heap_caps_malloc(queue_depth*sizeof(SpoolItem),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!queue_storage){last_error=ESP_ERR_NO_MEM;return;}
    queue=xQueueCreateStatic(queue_depth,sizeof(SpoolItem),queue_storage,&queue_control);
    if(!queue){heap_caps_free(queue_storage);queue_storage=nullptr;last_error=ESP_ERR_NO_MEM;return;}
    ready=free_count>0;
    if(xTaskCreate(worker,"iq_spool",4096,nullptr,2,nullptr)!=pdPASS){ready=false;last_error=ESP_ERR_NO_MEM;vQueueDelete(queue);queue=nullptr;heap_caps_free(queue_storage);queue_storage=nullptr;return;}
    initialized=true;
    ESP_LOGI("iq_spool","Queue payload %u bytes in PSRAM, %u slots",unsigned(queue_depth*sizeof(SpoolItem)),queue_depth);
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
        cJSON_AddBoolToObject(o,"reclamation_enabled",true);
        cJSON_AddBoolToObject(o,"automatic_reclamation",spool_auto_enabled());
        cJSON_AddNumberToObject(o,"inventory_version",1);cJSON_AddNumberToObject(o,"free_slots",free_count);
        ciqdiag::add_u64(o,"boot_reclaimed_slots",reclaimed);
    }
    xSemaphoreGive(mutex);return o;
}
cJSON* spool_verify_receipt(const cJSON* body,int& status,bool reclaim){
    auto error=[&](int code,const char* msg){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",msg);return o;};
    const char* keys[]={"ledger_id","slot","boot_id","sha256","record_count"};
    if(!cJSON_IsObject(body))return error(400,"invalid receipt");
    unsigned mask=0;
    for(auto* p=body->child;p;p=p->next){
        unsigned i=0;while(i<5&&(!p->string||std::strcmp(p->string,keys[i])))++i;
        if(i==5||(mask&(1u<<i)))return error(400,"unknown or duplicate field");
        mask|=1u<<i;
    }
    if(mask!=31)return error(400,"missing field");
    auto field=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(body,k);};
    auto hex=[&](const char* k,size_t n){const auto* p=field(k);if(!cJSON_IsString(p)||std::strlen(p->valuestring)!=n)return false;
        for(const char* c=p->valuestring;*c;++c)if(!((*c>='0'&&*c<='9')||(*c>='a'&&*c<='f')))return false;
        return true;};
    auto* sn=field("slot");auto* rn=field("record_count");
    if(!hex("ledger_id",32)||!hex("boot_id",32)||!hex("sha256",64)||!cJSON_IsNumber(sn)||sn->valuedouble!=sn->valueint||
       sn->valueint<0||sn->valueint>=int(sectors)||!cJSON_IsNumber(rn)||rn->valuedouble!=rn->valueint||rn->valueint<1||rn->valueint>100)
        return error(400,"invalid receipt identity");
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> ledger(tap_event_status(),&cJSON_Delete);
    const auto* id=ledger?cJSON_GetObjectItemCaseSensitive(ledger.get(),"ledger_id"):nullptr;
    if(!cJSON_IsString(id)||!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ledger.get(),"storage_ok"))||
       std::strcmp(id->valuestring,field("ledger_id")->valuestring))return error(409,"ledger mismatch");
    if(!mutex||!part||!initialized)return error(503,"spool unavailable");
    std::unique_ptr<SpoolSector> b(new(std::nothrow) SpoolSector);if(!b)return error(503,"allocation failed");
    const unsigned slot=unsigned(sn->valueint);
    xSemaphoreTake(mutex,portMAX_DELAY);
    const bool valid=read(slot,*b)&&inspect_sector(*b,slot)==SectorState::valid;
    xSemaphoreGive(mutex);
    if(!valid)return error(409,"sector unavailable");
    uint8_t digest[32];const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if(!md||mbedtls_md(md,b->data(),b->size(),digest))return error(503,"hash failed");
    char sha[65],epoch[33];ciqdiag::hex(digest,32,sha);ciqdiag::hex(b->data()+8,16,epoch);
    if(std::strcmp(sha,field("sha256")->valuestring)||std::strcmp(epoch,field("boot_id")->valuestring)||
       spool_get(b->data()+62,2)!=unsigned(rn->valueint))return error(409,"sector receipt mismatch");
    if(reclaim){
        // Recheck exact original bytes under the same mutex as writer and erase.
        // Interrupted erase is safe for acknowledged data; nonempty torn sector
        // is quarantined on next boot, never automatically erased.
        xSemaphoreTake(mutex,portMAX_DELAY);
        const bool same=last_error==ESP_OK&&states[slot]==SectorState::valid&&read(slot,*verify)&&*verify==*b;
        if(!same){xSemaphoreGive(mutex);return error(409,"sector changed or spool locked");}
        const auto e=esp_partition_erase_range(part,size_t(slot)*spool_sector_size,spool_sector_size);
        if(e!=ESP_OK||!read(slot,*verify)||inspect_sector(*verify,slot)!=SectorState::empty){
            states[slot]=SectorState::torn;--valid_count;++torn_count;last_error=e==ESP_OK?ESP_ERR_INVALID_CRC:e;ready=false;
            xSemaphoreGive(mutex);return error(503,"erase uncertain; sector quarantined");
        }
        states[slot]=SectorState::empty;--valid_count;++free_count;++reclaimed;
        committed_records-=spool_get(b->data()+62,2);
        ready=true;xSemaphoreGive(mutex);
    }
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"verified",true);
    cJSON_AddBoolToObject(o,"reclamation_enabled",reclaim);cJSON_AddBoolToObject(o,"erased",reclaim);
    cJSON_AddStringToObject(o,"ledger_id",id->valuestring);cJSON_AddNumberToObject(o,"slot",slot);
    cJSON_AddStringToObject(o,"boot_id",epoch);cJSON_AddStringToObject(o,"sha256",sha);cJSON_AddNumberToObject(o,"record_count",rn->valueint);
    status=200;return o;
}
cJSON* spool_inventory(unsigned start,unsigned limit){
    if(!initialized||!mutex||start>=sectors||!limit||limit>32)return nullptr;
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    auto* rows=cJSON_AddArrayToObject(o,"slots");if(!rows){cJSON_Delete(o);return nullptr;}
    const auto end=std::min(sectors,start+limit);bool ok=true;
    xSemaphoreTake(mutex,portMAX_DELAY);
    const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    for(unsigned slot=start;slot<end&&ok;++slot){
        auto* row=cJSON_CreateObject();if(!row||!cJSON_AddItemToArray(rows,row)){cJSON_Delete(row);ok=false;break;}
        cJSON_AddNumberToObject(row,"slot",slot);
        const auto st=states[slot];
        cJSON_AddStringToObject(row,"state",st==SectorState::valid?"valid":st==SectorState::empty?"empty":"torn");
        if(st==SectorState::valid){
            uint8_t digest[32];char hex[65];
            if(!read(slot,*verify)||inspect_sector(*verify,slot)!=SectorState::valid||!md||mbedtls_md(md,verify->data(),verify->size(),digest)){ok=false;break;}
            ciqdiag::hex(digest,32,hex);if(!cJSON_AddStringToObject(row,"sha256",hex))ok=false;
        }
    }
    xSemaphoreGive(mutex);
    if(!ok){cJSON_Delete(o);return nullptr;}
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddNumberToObject(o,"next",end);cJSON_AddBoolToObject(o,"more",end<sectors);return o;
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
