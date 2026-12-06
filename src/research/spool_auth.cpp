#include "spool_auth.hpp"
#include "telemetry_spool.hpp"
#include "diagnostics.hpp"
#include "esp_random.h"
#include "nvs.h"
#include "mbedtls/md.h"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
namespace ciq {
namespace {
// Only HTTP server task modifies credentials after initialization.
std::array<uint8_t,32> key{};
std::array<uint8_t,16> nonce{};
std::atomic<bool> enabled{false};
bool storage_ok=false;
constexpr char domain[]="CIQSPOOL1";
void renew(){esp_fill_random(nonce.data(),nonce.size());}
bool unhex(const char* s,uint8_t* out,size_t n){
    if(!s||std::strlen(s)!=n*2)return false;
    auto digit=[](char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    for(size_t i=0;i<n;++i){const int a=digit(s[2*i]),b=digit(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t(a*16+b);}return true;
}
bool authenticate(httpd_req_t* req,const uint8_t* body,size_t size){
    if(!enabled.load()||!storage_ok)return false;
    char hex[65]{};uint8_t supplied[32]{},expected[32]{},message[57]{};
    if(httpd_req_get_hdr_value_len(req,"X-CIQ-Spool-Auth")!=64||
       httpd_req_get_hdr_value_str(req,"X-CIQ-Spool-Auth",hex,sizeof(hex))!=ESP_OK||!unhex(hex,supplied,32))return false;
    std::memcpy(message,domain,9);std::memcpy(message+9,nonce.data(),16);
    const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if(!md||mbedtls_md(md,body,size,message+25)||mbedtls_md_hmac(md,key.data(),key.size(),message,sizeof(message),expected))return false;
    volatile uint8_t diff=0;for(size_t i=0;i<32;++i)diff=uint8_t(diff|(supplied[i]^expected[i]));
    if(diff)return false;
    renew();return true;
}
esp_err_t reply(httpd_req_t* req,int code,const char* body){
    httpd_resp_set_status(req,code==200?"200 OK":code==400?"400 Bad Request":code==403?"403 Forbidden":code==409?"409 Conflict":"503 Service Unavailable");
    httpd_resp_set_type(req,"application/json");httpd_resp_set_hdr(req,"Cache-Control","no-store");
    return httpd_resp_sendstr(req,body?body:"{}");
}
}
void spool_auth_init(){
    nvs_handle_t h;auto e=nvs_open("iq_spool_auth",NVS_READWRITE,&h);if(e!=ESP_OK)return;
    size_t n=key.size();e=nvs_get_blob(h,"key_v1",key.data(),&n);nvs_close(h);
    if(e==ESP_ERR_NVS_NOT_FOUND){storage_ok=true;return;}
    if(e!=ESP_OK||n!=key.size()){key.fill(0);return;}
    storage_ok=true;renew();enabled=true;
}
bool spool_auto_enabled(){return enabled.load();}
cJSON* spool_auth_status(){
    auto* o=cJSON_CreateObject();if(!o)return nullptr;
    cJSON_AddNumberToObject(o,"v",1);cJSON_AddBoolToObject(o,"enabled",enabled.load()&&storage_ok);
    cJSON_AddBoolToObject(o,"storage_ok",storage_ok);
    if(enabled.load()&&storage_ok){char s[33];ciqdiag::hex(nonce.data(),nonce.size(),s);cJSON_AddStringToObject(o,"challenge",s);}
    else cJSON_AddNullToObject(o,"challenge");
    return o;
}
cJSON* spool_auth_configure(const cJSON* body,int& status){
    auto error=[&](int code,const char* msg){status=code;auto* o=cJSON_CreateObject();if(o)cJSON_AddStringToObject(o,"error",msg);return o;};
    if(!cJSON_IsObject(body)||!body->child||body->child->next||!body->child->string||
       std::strcmp(body->child->string,"enabled")||!cJSON_IsBool(body->child))return error(400,"expected enabled boolean");
    const bool on=cJSON_IsTrue(body->child);
    // Rotate on each explicit enable; never return the secret over HTTP.
    enabled=false;key.fill(0);
    nvs_handle_t h;auto e=nvs_open("iq_spool_auth",NVS_READWRITE,&h);
    if(e!=ESP_OK){storage_ok=false;return error(503,"credential storage unavailable");}
    if(on){esp_fill_random(key.data(),key.size());e=nvs_set_blob(h,"key_v1",key.data(),key.size());}
    else {e=nvs_erase_key(h,"key_v1");if(e==ESP_ERR_NVS_NOT_FOUND)e=ESP_OK;}
    if(e==ESP_OK)e=nvs_commit(h);
    nvs_close(h);
    if(e!=ESP_OK){key.fill(0);storage_ok=false;return error(503,"credential commit failed; verify after reboot");}
    storage_ok=true;
    if(on){
        renew();enabled=true;
        char s[65];ciqdiag::hex(key.data(),key.size(),s);
        printf("\nCIQ spool collector key (USB serial only; save securely): %s\n",s);fflush(stdout);std::memset(s,0,sizeof(s));
    }
    status=200;return spool_auth_status();
}
esp_err_t spool_auto_handler(httpd_req_t* req){
    if(!req->content_len||req->content_len>1024){reply(req,400,"{}");return ESP_FAIL;}
    std::unique_ptr<char[]> body(new(std::nothrow) char[req->content_len+1]);if(!body){reply(req,503,"{}");return ESP_FAIL;}
    size_t n=0;while(n<req->content_len){const int r=httpd_req_recv(req,body.get()+n,req->content_len-n);if(r<=0){reply(req,400,"{}");return ESP_FAIL;}n+=size_t(r);}
    if(std::memchr(body.get(),0,n))return reply(req,400,"{}");
    body[n]=0;
    if(!authenticate(req,reinterpret_cast<const uint8_t*>(body.get()),n))return reply(req,403,"{}");
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(body.get(),nullptr,1),&cJSON_Delete);
    int status=503;auto* o=spool_verify_receipt(root.get(),status,true);
    if(!o)return reply(req,503,"{}");
    char* result=cJSON_PrintUnformatted(o);cJSON_Delete(o);
    const auto e=reply(req,result?status:503,result);free(result);return e;
}
}
