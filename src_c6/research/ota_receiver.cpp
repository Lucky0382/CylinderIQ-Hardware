#include "ota_receiver.hpp"
#include "../../src/research/ota_core.hpp"
#include "../../src/research/ota_uart_wire.hpp"
#include "esp_timer.h"
#include "cJSON.h"
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>

namespace ciq {
namespace {
iqota::Writer writer;
iqota::Cursor cursor;
iqota::Session session{};
uint64_t last_ms=0;
bool restarting=false;
uint64_t now_ms(){return uint64_t(esp_timer_get_time()/1000);}
void clear_session(){writer.abort();session={};cursor.begin(0);last_ms=0;}
void expire(){
    if(writer.active()&&now_ms()-last_ms>=60000){
        ESP_LOGW("c6_ota","Incomplete transfer expired; active boot unchanged");
        clear_session();
    }
}
void reply(int code,const char* json,int* status,char** response){
    *response=strdup(json);*status=*response?code:503;
}
void progress(int* status,char** response){
    char buf[80];snprintf(buf,sizeof(buf),"{\"next\":%u}",unsigned(cursor.next()));
    reply(200,buf,status,response);
}
void status_reply(int* status,char** response){
    auto* o=cJSON_CreateObject();if(!o){reply(503,"{}",status,response);return;}
    const auto* running=esp_ota_get_running_partition();
    const auto* boot=esp_ota_get_boot_partition();
    const auto* next=esp_ota_get_next_update_partition(nullptr);
    char id[33],sha[65];iqota::encode_hex(session.data(),session.size(),id);
    iqota::encode_hex(writer.digest().data(),writer.digest().size(),sha);
    cJSON_AddStringToObject(o,"target","ciq-c6");
    cJSON_AddBoolToObject(o,"ready",!restarting);
    cJSON_AddStringToObject(o,"running",running?running->label:"unknown");
    cJSON_AddStringToObject(o,"boot",boot?boot->label:"unknown");
    cJSON_AddNumberToObject(o,"max_bytes",next?next->size:0);
    cJSON_AddBoolToObject(o,"trial_pending",iqota::trial_pending());
    cJSON_AddNumberToObject(o,"trial_confirmation_window_s",iqota::trial_confirmation_window_s);
    cJSON_AddBoolToObject(o,"active",writer.active());
    cJSON_AddBoolToObject(o,"staged",writer.staged());
    cJSON_AddNumberToObject(o,"next",cursor.next());
    if(writer.active()||writer.staged()){
        cJSON_AddStringToObject(o,"session",id);
        cJSON_AddStringToObject(o,"staged_sha256",sha);
        cJSON_AddNumberToObject(o,"staged_bytes",writer.length());
    }else{
        cJSON_AddNullToObject(o,"session");
        cJSON_AddNullToObject(o,"staged_sha256");
        cJSON_AddNullToObject(o,"staged_bytes");
    }
    *response=cJSON_PrintUnformatted(o);cJSON_Delete(o);*status=*response?200:503;
}
void restart_task(void*){vTaskDelay(pdMS_TO_TICKS(750));esp_restart();}
}
bool ota_uart_dispatch(const char* method,const char* path,const char* body,int* status,char** response){
    // All mutation commands arrive over the dedicated internal wired bridge.
    // Authentication is enforced by the S3 HTTP service, not by the session ID.
    if(strncmp(path,"/research/ota/",14)!=0)return false;
    expire();
    const char* action=path+14;
    if(!strcmp(method,"GET")&&!strcmp(action,"status")){status_reply(status,response);return true;}
    if(strcmp(method,"POST")||restarting){reply(409,"{\"error\":\"unavailable\"}",status,response);return true;}
    if(!strcmp(action,"begin")){
        iqota::Begin b;
        if(!iqota::parse_begin(body,b)){reply(400,"{\"error\":\"manifest\"}",status,response);return true;}
        if(writer.active()&&b.id==session&&writer.length()==b.length&&writer.digest()==b.digest){
            last_ms=now_ms();progress(status,response);return true;
        }
        if(writer.active()||writer.staged()){reply(409,"{\"error\":\"busy\"}",status,response);return true;}
        const auto e=writer.begin(b.length,b.digest,true);
        if(e!=ESP_OK){clear_session();reply(409,"{\"error\":\"begin_failed\"}",status,response);return true;}
        session=b.id;cursor.begin(b.length);last_ms=now_ms();progress(status,response);return true;
    }
    if(!strcmp(action,"chunk")){
        std::unique_ptr<iqota::Chunk> c(new(std::nothrow) iqota::Chunk);
        if(!c){reply(503,"{}",status,response);return true;}
        if(!iqota::parse_chunk(body,*c)||c->id!=session||!writer.active()){
            reply(409,"{\"error\":\"session\"}",status,response);return true;
        }
        const auto decision=cursor.check(*c);
        if(decision==iqota::Cursor::Result::reject){reply(409,"{\"error\":\"offset\"}",status,response);return true;}
        if(decision==iqota::Cursor::Result::next){
            if(writer.write(c->bytes.data(),c->size)!=ESP_OK||!cursor.commit(*c)){
                clear_session();reply(500,"{\"error\":\"write\"}",status,response);return true;
            }
        }
        last_ms=now_ms();progress(status,response);return true;
    }
    if(!strcmp(action,"confirm")){
        if(!body||*body){reply(400,"{}",status,response);return true;}
        const auto e=iqota::confirm_trial();
        reply(e==ESP_OK?200:409,e==ESP_OK?"{\"confirmed\":true}":"{\"error\":\"not_pending\"}",status,response);return true;
    }
    iqota::Session id{};
    if(!iqota::parse_session(body,id)||id!=session){reply(409,"{\"error\":\"session\"}",status,response);return true;}
    if(!strcmp(action,"finish")){
        if(writer.staged()){progress(status,response);return true;}
        if(!writer.active()||!cursor.complete()){reply(409,"{\"error\":\"incomplete\"}",status,response);return true;}
        if(writer.finish()!=ESP_OK){clear_session();reply(400,"{\"error\":\"verification\"}",status,response);return true;}
        progress(status,response);return true;
    }
    if(!strcmp(action,"discard")){
        clear_session();reply(200,"{\"discarded\":true}",status,response);return true;
    }
    if(!strcmp(action,"activate")){
        if(!writer.staged()||writer.activate()!=ESP_OK){reply(409,"{\"error\":\"activation\"}",status,response);return true;}
        restarting=true;reply(200,"{\"activated\":true,\"restarting\":true}",status,response);
        // Acknowledge before reset; never send an automatic confirm.
        if(xTaskCreate(restart_task,"ota_restart",2048,nullptr,3,nullptr)!=pdPASS)esp_restart();
        return true;
    }
    reply(404,"{}",status,response);return true;
}
}
