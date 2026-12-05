#include "ota_service.hpp"
#include "ota_core.hpp"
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
}
