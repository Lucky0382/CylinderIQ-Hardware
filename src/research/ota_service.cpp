#include "ota_service.hpp"
#include "ota_core.hpp"
#include "ota_uart_wire.hpp"
#include "uart_bridge.h"
#include <cmath>
#include <new>
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "cJSON.h"
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace ciq {
namespace {
constexpr const char* TAG="ciq_ota";
using iqota::Digest;
Digest secret{};
std::array<uint8_t,16> nonce{};
bool ready=false,restarting=false;
iqota::Writer writer;
using Buffer=std::unique_ptr<uint8_t,decltype(&free)>;
void hex(const uint8_t* p,size_t n,char* out){
    for(size_t i=0;i<n;++i)snprintf(out+i*2,3,"%02x",unsigned(p[i]));
}
int digit(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
bool unhex(const char* s,uint8_t* out,size_t n){
    if(!s||strlen(s)!=n*2)return false;
    for(size_t i=0;i<n;++i){const int a=digit(s[2*i]),b=digit(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}
    return true;
}
bool header_digest(httpd_req_t* req,const char* name,Digest& value){
    char buf[65]{};
    return httpd_req_get_hdr_value_len(req,name)==64&&
           httpd_req_get_hdr_value_str(req,name,buf,sizeof(buf))==ESP_OK&&unhex(buf,value.data(),value.size());
}
void renew_nonce(){esp_fill_random(nonce.data(),nonce.size());}
// HMAC-SHA256 over ASCII CIQOTA1 + one action byte + nonce[16] + length LE64 + SHA256[32].
// 1=upload, 2=activate staged image, 3=confirm trial, 4=discard staged image.
// For confirm use length 0 and all-zero digest. One-use nonce, not a password in HTTP.
bool authorize(httpd_req_t* req,uint8_t action,uint64_t length,const Digest& digest){
    if(!ready||restarting)return false;
    Digest supplied{},expected{};
    if(!header_digest(req,"X-CIQ-Auth",supplied))return false;
    uint8_t data[64]{};
    memcpy(data,"CIQOTA1",7);data[7]=action;memcpy(data+8,nonce.data(),16);
    for(size_t i=0;i<8;++i)data[24+i]=uint8_t(length>>(8*i));
    memcpy(data+32,digest.data(),digest.size());
    const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if(!md||mbedtls_md_hmac(md,secret.data(),secret.size(),data,sizeof(data),expected.data())||
       !iqota::constant_equal(supplied.data(),expected.data(),expected.size()))return false;
    renew_nonce();return true;
}
esp_err_t reply(httpd_req_t* req,const char* status,const char* body){
    httpd_resp_set_status(req,status);httpd_resp_set_type(req,"application/json");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");return httpd_resp_sendstr(req,body);
}
esp_err_t reject(httpd_req_t* req,const char* status,const char* body){
    // Close on rejected streaming request so unread body cannot poison a later request.
    reply(req,status,body);return ESP_FAIL;
}
void restart_task(void*){vTaskDelay(pdMS_TO_TICKS(750));esp_restart();}
}
esp_err_t ota_service_init(){
    // Called after Wi-Fi initialization so random key generation has hardware entropy.
    nvs_handle_t h;auto e=nvs_open("ciq_ota",NVS_READWRITE,&h);
    if(e!=ESP_OK)return e;
    size_t n=secret.size();bool created=false;
    e=nvs_get_blob(h,"maint_key_v1",secret.data(),&n);
    if(e==ESP_ERR_NVS_NOT_FOUND){
        esp_fill_random(secret.data(),secret.size());
        e=nvs_set_blob(h,"maint_key_v1",secret.data(),secret.size());
        if(e==ESP_OK)e=nvs_commit(h);
        created=e==ESP_OK;
    }else if(e==ESP_OK&&n!=secret.size())e=ESP_ERR_INVALID_SIZE;
    nvs_close(h);if(e!=ESP_OK)return e;
    if(created){
        char key[65];hex(secret.data(),secret.size(),key);
        // One-time local serial output only. Never include in JSON/telemetry or source.
        printf("\nCIQ OTA maintenance key (save securely; shown only on creation): %s\n",key);fflush(stdout);
        memset(key,0,sizeof(key));
    }
    renew_nonce();ready=true;return ESP_OK;
}
esp_err_t ota_status_handler(httpd_req_t* req){
    auto* obj=cJSON_CreateObject();if(!obj)return reply(req,"503 Service Unavailable","{}");
    char challenge[33],sha[65];hex(nonce.data(),nonce.size(),challenge);hex(writer.digest().data(),32,sha);
    const auto* run=esp_ota_get_running_partition();const auto* boot=esp_ota_get_boot_partition();
    const auto* next=esp_ota_get_next_update_partition(nullptr);
    cJSON_AddBoolToObject(obj,"ready",ready&&!restarting);
    cJSON_AddStringToObject(obj,"target","ciq-s3");
    cJSON_AddStringToObject(obj,"challenge",challenge);
    cJSON_AddStringToObject(obj,"running",run?run->label:"unknown");
    cJSON_AddStringToObject(obj,"boot",boot?boot->label:"unknown");
    cJSON_AddNumberToObject(obj,"max_bytes",next?next->size:0);
    cJSON_AddBoolToObject(obj,"trial_pending",iqota::trial_pending());
    cJSON_AddNumberToObject(obj,"trial_confirmation_window_s",iqota::trial_confirmation_window_s);
    cJSON_AddBoolToObject(obj,"staged",writer.staged());
    if(writer.staged()){cJSON_AddStringToObject(obj,"staged_sha256",sha);cJSON_AddNumberToObject(obj,"staged_bytes",writer.length());}
    else{cJSON_AddNullToObject(obj,"staged_sha256");cJSON_AddNullToObject(obj,"staged_bytes");}
    char* body=cJSON_PrintUnformatted(obj);cJSON_Delete(obj);
    if(!body)return reply(req,"503 Service Unavailable","{}");
    const auto e=reply(req,"200 OK",body);free(body);return e;
}
esp_err_t ota_upload_handler(httpd_req_t* req){
    Digest digest{};
    if(req->content_len<256||!header_digest(req,"X-CIQ-SHA256",digest))
        return reject(req,"400 Bad Request","{\"error\":\"invalid_manifest\"}");
    const auto* target=esp_ota_get_next_update_partition(nullptr);
    if(!target||req->content_len>target->size)return reject(req,"413 Payload Too Large","{\"error\":\"image_too_large\"}");
    if(!authorize(req,1,req->content_len,digest))return reject(req,"403 Forbidden","{\"error\":\"authorization\"}");
    Buffer buffer(static_cast<uint8_t*>(heap_caps_malloc(4096,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),free);
    if(!buffer)return reject(req,"503 Service Unavailable","{\"error\":\"memory\"}");
    auto e=writer.begin(req->content_len,digest);
    if(e!=ESP_OK)return reject(req,"409 Conflict","{\"error\":\"writer_unavailable\"}");
    const int64_t deadline=esp_timer_get_time()+180000000;
    size_t remaining=req->content_len;
    while(remaining){
        if(esp_timer_get_time()>deadline){writer.abort();return reject(req,"408 Request Timeout","{\"error\":\"upload_timeout\"}");}
        const int n=httpd_req_recv(req,reinterpret_cast<char*>(buffer.get()),remaining>4096?4096:remaining);
        if(n<=0){writer.abort();return reject(req,"400 Bad Request","{\"error\":\"upload_interrupted\"}");}
        e=writer.write(buffer.get(),static_cast<size_t>(n));
        if(e!=ESP_OK){writer.abort();return reject(req,"500 Internal Server Error","{\"error\":\"flash_write\"}");}
        remaining-=static_cast<size_t>(n);
    }
    e=writer.finish();if(e!=ESP_OK){writer.abort();return reply(req,"400 Bad Request","{\"error\":\"image_verification\"}");}
    return reply(req,"200 OK","{\"staged\":true,\"rebooted\":false}");
}
esp_err_t ota_activate_handler(httpd_req_t* req){
    if(req->content_len)return reject(req,"400 Bad Request","{\"error\":\"empty_body_required\"}");
    if(!writer.staged())return reply(req,"409 Conflict","{\"error\":\"not_staged\"}");
    if(!authorize(req,2,writer.length(),writer.digest()))return reply(req,"403 Forbidden","{\"error\":\"authorization\"}");
    const auto e=writer.activate();
    if(e!=ESP_OK)return reply(req,"500 Internal Server Error","{\"error\":\"boot_selection\"}");
    restarting=true;
    const auto response=reply(req,"200 OK","{\"activated\":true,\"restarting\":true}");
    if(xTaskCreate(restart_task,"ota_restart",2048,nullptr,3,nullptr)!=pdPASS)esp_restart();
    return response;
}
esp_err_t ota_confirm_handler(httpd_req_t* req){
    if(req->content_len)return reject(req,"400 Bad Request","{\"error\":\"empty_body_required\"}");
    if(!authorize(req,3,0,Digest{}))return reply(req,"403 Forbidden","{\"error\":\"authorization\"}");
    const auto e=iqota::confirm_trial();
    return e==ESP_OK?reply(req,"200 OK","{\"confirmed\":true}"):reply(req,"409 Conflict","{\"error\":\"not_pending\"}");
}
esp_err_t ota_discard_handler(httpd_req_t* req){
    if(req->content_len)return reject(req,"400 Bad Request","{\"error\":\"empty_body_required\"}");
    if(!writer.staged())return reply(req,"409 Conflict","{\"error\":\"not_staged\"}");
    if(!authorize(req,4,writer.length(),writer.digest()))return reply(req,"403 Forbidden","{\"error\":\"authorization\"}");
    writer.abort();return reply(req,"200 OK","{\"discarded\":true}");
}

namespace {
using Json=std::unique_ptr<cJSON,decltype(&cJSON_Delete)>;
using Text=std::unique_ptr<char,decltype(&free)>;
Json c6_call(const char* method,const char* path,const char* body,int& status,bool retry=false){
    char* response=nullptr;
    bool received=uart_bridge_ota_c6(method,path,body,&status,&response);
    if(!received&&retry){
        free(response);response=nullptr;
        received=uart_bridge_ota_c6(method,path,body,&status,&response);
    }
    Text owned(response,free);
    if(!received||!response){status=504;return Json(nullptr,cJSON_Delete);}
    Json parsed(cJSON_ParseWithOpts(response,nullptr,1),cJSON_Delete);
    if(!cJSON_IsObject(parsed.get())){status=502;return Json(nullptr,cJSON_Delete);}
    return parsed;
}
cJSON* field(const Json& obj,const char* name){return cJSON_GetObjectItemCaseSensitive(obj.get(),name);}
bool flag(const Json& obj,const char* name){return cJSON_IsTrue(field(obj,name));}
bool number(const Json& obj,const char* name,uint32_t& out){
    const auto* x=field(obj,name);
    if(!cJSON_IsNumber(x)||!std::isfinite(x->valuedouble)||x->valuedouble<0||
        x->valuedouble>UINT32_MAX||std::floor(x->valuedouble)!=x->valuedouble)return false;
    out=static_cast<uint32_t>(x->valuedouble);return true;
}
Json c6_status(){
    int status=503;auto obj=c6_call("GET","/research/ota/status","",status);
    const auto* target=field(obj,"target");
    if(status!=200||!cJSON_IsString(target)||strcmp(target->valuestring,"ciq-c6"))return Json(nullptr,cJSON_Delete);
    return obj;
}
bool progress_call(const char* path,const char* body,uint32_t next){
    int status=503;auto response=c6_call("POST",path,body,status,true);
    uint32_t observed=0;
    return status==200&&number(response,"next",observed)&&observed==next;
}
void c6_abort(const char* id){
    int status=503;auto response=c6_call("POST","/research/ota/discard",id,status,true);
    if(status!=200)ESP_LOGW(TAG,"C6 transfer cleanup not confirmed; inspect remote status");
}
bool c6_manifest(const Json& state,iqota::Session& id,uint32_t& length,Digest& digest){
    const auto* s=field(state,"session");const auto* d=field(state,"staged_sha256");
    return cJSON_IsString(s)&&iqota::parse_session(s->valuestring,id)&&
        cJSON_IsString(d)&&unhex(d->valuestring,digest.data(),digest.size())&&
        number(state,"staged_bytes",length)&&length>=256;
}
esp_err_t json_reply(httpd_req_t* req,const Json& obj){
    Text body(cJSON_PrintUnformatted(obj.get()),free);
    return body?reply(req,"200 OK",body.get()):reply(req,"503 Service Unavailable","{}");
}
}
esp_err_t ota_c6_status_handler(httpd_req_t* req){
    auto state=c6_status();
    if(!state)return reply(req,"503 Service Unavailable","{\"error\":\"c6_unavailable\"}");
    char challenge[33];hex(nonce.data(),nonce.size(),challenge);
    const bool available=ready&&!restarting&&flag(state,"ready");
    cJSON_DeleteItemFromObjectCaseSensitive(state.get(),"ready");
    cJSON_AddBoolToObject(state.get(),"ready",available);
    cJSON_AddStringToObject(state.get(),"challenge",challenge);
    return json_reply(req,state);
}
esp_err_t ota_c6_upload_handler(httpd_req_t* req){
    Digest digest{};
    if(req->content_len<256||req->content_len>UINT32_MAX||!header_digest(req,"X-CIQ-SHA256",digest))
        return reject(req,"400 Bad Request","{\"error\":\"invalid_manifest\"}");
    if(!authorize(req,11,req->content_len,digest))return reject(req,"403 Forbidden","{\"error\":\"authorization\"}");
    if(iqota::trial_pending()||writer.staged())return reject(req,"409 Conflict","{\"error\":\"s3_update_pending\"}");
    auto state=c6_status();
    if(!state)return reject(req,"503 Service Unavailable","{\"error\":\"c6_unavailable\"}");
    uint32_t capacity=0;
    if(!number(state,"max_bytes",capacity)||req->content_len>capacity)
        return reject(req,"413 Payload Too Large","{\"error\":\"image_too_large\"}");
    if(!flag(state,"ready")||flag(state,"active")||flag(state,"staged")||flag(state,"trial_pending"))
        return reject(req,"409 Conflict","{\"error\":\"c6_update_pending\"}");
    iqota::Begin manifest;manifest.length=static_cast<uint32_t>(req->content_len);manifest.digest=digest;
    do{esp_fill_random(manifest.id.data(),manifest.id.size());}while(!iqota::session_valid(manifest.id));
    char id[33];iqota::encode_hex(manifest.id.data(),manifest.id.size(),id);
    auto begin=iqota::encode_begin(manifest);
    Buffer buffer(static_cast<uint8_t*>(heap_caps_malloc(iqota::chunk_max,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)),free);
    std::unique_ptr<iqota::ChunkText> frame(new(std::nothrow) iqota::ChunkText);
    if(!buffer||!frame)return reject(req,"503 Service Unavailable","{\"error\":\"memory\"}");
    if(!progress_call("/research/ota/begin",begin.data(),0)){
        c6_abort(id);return reject(req,"502 Bad Gateway","{\"error\":\"c6_begin\"}");
    }
    const int64_t deadline=esp_timer_get_time()+180000000;
    uint32_t offset=0;
    while(offset<manifest.length){
        if(esp_timer_get_time()>deadline){c6_abort(id);return reject(req,"408 Request Timeout","{\"error\":\"upload_timeout\"}");}
        const size_t remaining=manifest.length-offset;
        const size_t want=remaining<iqota::chunk_max?remaining:iqota::chunk_max;
        // Coalesce short socket reads into bounded UART chunks.
        size_t got=0;
        while(got<want){
            if(esp_timer_get_time()>deadline){c6_abort(id);return reject(req,"408 Request Timeout","{\"error\":\"upload_timeout\"}");}
            const int n=httpd_req_recv(req,reinterpret_cast<char*>(buffer.get()+got),want-got);
            if(n<=0){c6_abort(id);return reject(req,"400 Bad Request","{\"error\":\"upload_interrupted\"}");}
            got+=static_cast<size_t>(n);
        }
        if(!iqota::encode_chunk(manifest.id,offset,buffer.get(),got,*frame)||
           !progress_call("/research/ota/chunk",frame->data(),offset+static_cast<uint32_t>(got))){
            c6_abort(id);return reject(req,"502 Bad Gateway","{\"error\":\"c6_chunk\"}");
        }
        offset+=static_cast<uint32_t>(got);
        vTaskDelay(1);
    }
    if(!progress_call("/research/ota/finish",id,manifest.length)){
        c6_abort(id);return reply(req,"502 Bad Gateway","{\"error\":\"c6_image_verification\"}");
    }
    state=c6_status();iqota::Session observed{};uint32_t length=0;Digest check{};
    if(!flag(state,"staged")||!c6_manifest(state,observed,length,check)||observed!=manifest.id||
       length!=manifest.length||check!=digest){
        c6_abort(id);return reply(req,"502 Bad Gateway","{\"error\":\"c6_stage_unconfirmed\"}");
    }
    return reply(req,"200 OK","{\"target\":\"ciq-c6\",\"staged\":true,\"rebooted\":false}");
}
namespace {
esp_err_t c6_action(httpd_req_t* req,uint8_t action,const char* path){
    if(req->content_len)return reject(req,"400 Bad Request","{\"error\":\"empty_body_required\"}");
    auto state=c6_status();
    if(!state)return reply(req,"503 Service Unavailable","{\"error\":\"c6_unavailable\"}");
    iqota::Session id{};Digest digest{};uint32_t length=0;char body[33]{};
    if(action==13){
        if(!flag(state,"trial_pending"))return reply(req,"409 Conflict","{\"error\":\"not_pending\"}");
    }else{
        if((action==12&&!flag(state,"staged"))||
           (action==14&&!flag(state,"staged")&&!flag(state,"active"))||
           !c6_manifest(state,id,length,digest))
            return reply(req,"409 Conflict","{\"error\":\"no_transfer\"}");
        iqota::encode_hex(id.data(),id.size(),body);
    }
    if(!authorize(req,action,length,digest))return reply(req,"403 Forbidden","{\"error\":\"authorization\"}");
    if(action==12&&(iqota::trial_pending()||writer.staged()))return reply(req,"409 Conflict","{\"error\":\"s3_update_pending\"}");
    int status=503;auto response=c6_call("POST",path,body,status);
    // No blind retry of activation/confirmation; a timeout has an unknown outcome.
    if(status!=200||!response)return reply(req,"502 Bad Gateway","{\"error\":\"c6_action_unconfirmed\",\"inspect_status\":true}");
    return json_reply(req,response);
}
}
esp_err_t ota_c6_activate_handler(httpd_req_t* req){return c6_action(req,12,"/research/ota/activate");}
esp_err_t ota_c6_confirm_handler(httpd_req_t* req){return c6_action(req,13,"/research/ota/confirm");}
esp_err_t ota_c6_discard_handler(httpd_req_t* req){return c6_action(req,14,"/research/ota/discard");}

esp_err_t ota_tap_frame_handler(httpd_req_t* req){
    // A bounded ASCII envelope: canonical IEEE[16], colon, hex radio frame.
    // Authenticate every frame against the S3 key as well as the leaf's own
    // independent HMAC for firmware begin and control operations.
    if(req->content_len<63||req->content_len>139||((req->content_len-17)%2))
        return reject(req,"400 Bad Request","{\"error\":\"frame_length\"}");
    char body[140]{};size_t received=0;
    while(received<req->content_len){
        const int n=httpd_req_recv(req,body+received,req->content_len-received);
        if(n<=0)return reject(req,"400 Bad Request","{\"error\":\"body\"}");
        received+=static_cast<size_t>(n);
    }
    if(strlen(body)!=received||body[16]!=':')return reply(req,"400 Bad Request","{\"error\":\"frame\"}");
    for(size_t i=0;i<received;++i)if(i!=16&&digit(body[i])<0)
        return reply(req,"400 Bad Request","{\"error\":\"frame_hex\"}");
    Digest digest{};
    const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if(!md||mbedtls_md(md,reinterpret_cast<const uint8_t*>(body),received,digest.data()))
        return reply(req,"500 Internal Server Error","{\"error\":\"hash\"}");
    if(!authorize(req,21,received,digest))return reply(req,"403 Forbidden","{\"error\":\"authorization\"}");
    if(iqota::trial_pending()||writer.staged())return reply(req,"409 Conflict","{\"error\":\"s3_update_pending\"}");
    auto state=c6_status();
    if(!state)return reply(req,"503 Service Unavailable","{\"error\":\"c6_unavailable\"}");
    if(!flag(state,"ready")||flag(state,"active")||flag(state,"staged")||flag(state,"trial_pending"))
        return reply(req,"409 Conflict","{\"error\":\"c6_update_pending\"}");
    int status=503;auto result=c6_call("POST","/research/ota/tap/frame",body,status);
    if(status!=200||!result)return reply(req,"502 Bad Gateway","{\"error\":\"tapota_reply_unconfirmed\",\"inspect_status\":true}");
    const auto* frame=field(result,"frame");
    if(!cJSON_IsString(frame))return reply(req,"502 Bad Gateway","{\"error\":\"reply_frame\"}");
    char challenge[33];hex(nonce.data(),nonce.size(),challenge);
    cJSON_AddStringToObject(result.get(),"challenge",challenge);
    return json_reply(req,result);
}

}
