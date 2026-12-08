// CylinderIQ Hub V2 — http_server.cpp (ESP32-S3)
// Runs esp_http_server on port 80.
// All sensor, calculation, profile, wizard, and energy routes dispatch in-memory
// via api_dispatch(). Switch routes are forwarded to C6 via uart_bridge_request_c6().

#include "http_server.h"
#include "api_handlers.h"
#include "sensors.h"
#include "uart_bridge.h"
#include "wifi_ap.h"
#include "web_dashboard.h"
#include "research/sensor_runtime.hpp"
#include "research/commissioning.hpp"
#include "research/ota_service.hpp"
#include "research/diagnostics.hpp"
#include "calculations.h"
#include <cmath>
#include "research/archive_runtime.hpp"
#include "research/raw_archive.hpp"
#include "research/tap_event_store.hpp"
#include "research/clock_archive.hpp"
#include "research/calibration_runtime.hpp"
#include "research/thermal_analysis.hpp"
#include "research/tap_raw_archive.hpp"
#include "research/meter_archive.hpp"
#include "research/telemetry_spool.hpp"
#include "research/spool_auth.hpp"
#include "research/standing_loss_runtime.hpp"
#include "research/tap_event_ledger.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include <memory>
#include <new>
#include <cstdio>
#include <algorithm>

#include <string.h>
#include <stdlib.h>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"

static const char *TAG = "http_server_s3";

// ── CORS Headers ───────────────────────────────────────────────
static void add_cors_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin",  "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
}

static esp_err_t handler_options(httpd_req_t *req)
{
    add_cors_headers(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

// ── Helpers ───────────────────────────────────────────────────
static char *read_req_body(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 4096) {
        return NULL;
    }
    char *body = (char *)malloc(req->content_len + 1);
    if (!body) return NULL;
    int received = httpd_req_recv(req, body, req->content_len);
    if (received <= 0) {
        free(body);
        return NULL;
    }
    body[received] = '\0';
    return body;
}

static esp_err_t send_json_response(httpd_req_t *req, int status, const char *body)
{
    httpd_resp_set_type(req, "application/json");
    add_cors_headers(req);

    if      (status == 200) httpd_resp_set_status(req, "200 OK");
    else if (status == 204) httpd_resp_set_status(req, "204 No Content");
    else if (status == 400) httpd_resp_set_status(req, "400 Bad Request");
    else if (status == 403) httpd_resp_set_status(req, "403 Forbidden");
    else if (status == 404) httpd_resp_set_status(req, "404 Not Found");
    else if (status == 409) httpd_resp_set_status(req, "409 Conflict");
    else if (status == 503) httpd_resp_set_status(req, "503 Service Unavailable");
    else if (status == 504) httpd_resp_set_status(req, "504 Gateway Timeout");
    else                    httpd_resp_set_status(req, "500 Internal Server Error");

    const char *to_send = body ? body : "{}";
    const auto result=httpd_resp_send(req, to_send, strlen(to_send));
    if(result!=ESP_OK||status>=400||strncmp(req->uri,"/api/v1/sensors",15)==0||strcmp(req->uri,"/api/v1/diagnostics/s3")==0)
        ESP_LOGI(TAG,"HTTP %s status=%d send=%s internal_free=%u",req->uri,status,esp_err_to_name(result),unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)));
    return result;
}

// ── Local In-Memory S3 API Dispatcher ──────────────────────────
static esp_err_t dispatch_local_s3(httpd_req_t *req,
                                  const char  *method,
                                  const char  *path_override)
{
    char *body = read_req_body(req);
    const char *path = path_override ? path_override : req->uri;

    char *resp_body = NULL;
    int   resp_status = 200;

    api_dispatch(method, path, body ? body : "", &resp_body, &resp_status);
    if (body) free(body);

    esp_err_t err = send_json_response(req, resp_status, resp_body);
    if (resp_body) free(resp_body);
    return err;
}



// Interim bench/LAN archive. Authenticate before deployment on a shared network.
static void add_u64(cJSON* obj,const char* key,uint64_t value) {
    char b[24];snprintf(b,sizeof(b),"%llu",static_cast<unsigned long long>(value));
    cJSON_AddStringToObject(obj,key,b);
}
static bool parse_u64(const char* text,uint64_t& value) {
    if(!text||!*text)return false;
    value=0;
    for(;*text;++text){
        if(*text<'0'||*text>'9')return false;
        unsigned digit=static_cast<unsigned>(*text-'0');
        if(value>(UINT64_MAX-digit)/10)return false;
        value=value*10+digit;
    }
    return true;
}
static cJSON* archive_metadata(const ciq::ArchiveInfo& i) {
    cJSON* root=cJSON_CreateObject();if(!root)return nullptr;
    cJSON_AddNumberToObject(root,"v",ciq::archive_schema);
    cJSON_AddStringToObject(root,"boot_id",i.boot_id);
    cJSON_AddBoolToObject(root,"available",i.available);
    cJSON_AddNumberToObject(root,"capacity",i.capacity);
    cJSON_AddNumberToObject(root,"allocated_bytes",i.allocated_bytes);
    add_u64(root,"oldest",i.oldest);add_u64(root,"newest",i.newest);
    add_u64(root,"overwritten",i.overwritten);add_u64(root,"dropped",i.dropped);
    cJSON_AddStringToObject(root,"clock","monotonic_ms");
    return root;
}
static esp_err_t send_archive_json(httpd_req_t* req,int status,cJSON* root) {
    char* out=root?cJSON_PrintUnformatted(root):nullptr;cJSON_Delete(root);
    if(!out)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    auto result=send_json_response(req,status,out);free(out);return result;
}
static esp_err_t handler_archive_info(httpd_req_t* req) {
    auto i=ciq::archive_info();
    return send_archive_json(req,200,archive_metadata(i));
}
static esp_err_t handler_archive_page(httpd_req_t* req) {
    char query[128]{},boot[33]{},cursor[24]{},limit_text[8]{};
    uint64_t after=0,limit=16;
    const auto n=httpd_req_get_url_query_len(req);
    if(n) {
        if(n>=sizeof(query)||httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)
            return send_json_response(req,400,"{\"error\":\"invalid query\"}");
        auto get=[&](const char* k,char* dest,size_t size) {
            return httpd_query_key_value(query,k,dest,size);
        };
        auto e=get("boot_id",boot,sizeof(boot));
        if(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND)return send_json_response(req,400,"{\"error\":\"invalid boot_id\"}");
        e=get("after",cursor,sizeof(cursor));
        if((e==ESP_OK&&!parse_u64(cursor,after))||(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND))
            return send_json_response(req,400,"{\"error\":\"invalid cursor\"}");
        e=get("limit",limit_text,sizeof(limit_text));
        if((e==ESP_OK&&!parse_u64(limit_text,limit))||(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND))
            return send_json_response(req,400,"{\"error\":\"invalid limit\"}");
    }
    if(!limit||limit>ciq::archive_page_limit)
        return send_json_response(req,400,"{\"error\":\"limit must be 1 to 32\"}");
    std::unique_ptr<ciq::ArchiveRing::Entry[]> entries(new(std::nothrow) ciq::ArchiveRing::Entry[limit]);
    if(!entries)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    ciq::ArchiveInfo info;ciq::ArchiveRing::Page page;
    const auto status=ciq::archive_read(boot,after,entries.get(),static_cast<size_t>(limit),info,page);
    if(status==ciq::ArchiveRead::unavailable||status==ciq::ArchiveRead::busy)
        return send_json_response(req,503,"{\"error\":\"archive unavailable or busy\"}");
    auto* root=archive_metadata(info);
    if(!root)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    if(status!=ciq::ArchiveRead::ok){
        cJSON_AddStringToObject(root,"error",status==ciq::ArchiveRead::wrong_boot?"boot_changed":"invalid_cursor");
        return send_archive_json(req,409,root);
    }
    add_u64(root,"lost",page.lost);add_u64(root,"next_cursor",page.next_cursor);
    cJSON_AddBoolToObject(root,"more",page.next_cursor<page.newest);
    auto* array=cJSON_AddArrayToObject(root,"records");
    if(!array){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
    for(size_t i=0;i<page.count;++i){
        const auto& entry=entries[i];const auto& r=entry.value;
        auto* o=cJSON_CreateObject();
        if(!o){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
        cJSON_AddItemToArray(array,o);
        add_u64(o,"seq",entry.seq);add_u64(o,"mono_ms",r.mono_ms);
        add_u64(o,"sample_ms",r.sample_ms);add_u64(o,"tundish_sample_ms",r.tundish_sample_ms);
        add_u64(o,"flow_edge_ms",r.flow_edge_ms);add_u64(o,"flow_sequence",r.flow_sequence);
        cJSON_AddNumberToObject(o,"sensor_revision",r.sensor_revision);
        cJSON_AddNumberToObject(o,"reasons",r.reasons);cJSON_AddNumberToObject(o,"flags",r.flags);
        cJSON_AddNumberToObject(o,"phase",r.phase);
        cJSON_AddNumberToObject(o,"outlet_c",r.temperature_c[0]);
        cJSON_AddNumberToObject(o,"inlet_c",r.temperature_c[1]);
        cJSON_AddNumberToObject(o,"mains_c",r.temperature_c[2]);
        cJSON_AddNumberToObject(o,"tundish_c",r.temperature_c[3]);
        cJSON_AddNumberToObject(o,"target_c",r.target_c);
        cJSON_AddNumberToObject(o,"capacity_l",r.capacity_l);
        cJSON_AddNumberToObject(o,"raw_l",r.raw_l);
        cJSON_AddNumberToObject(o,"gated_l",r.gated_l);
        cJSON_AddNumberToObject(o,"reference_35c_l",r.reference_35c_l);
        auto* raw=cJSON_AddArrayToObject(o,"comparison_raw_l");
        auto* gated=cJSON_AddArrayToObject(o,"comparison_gated_l");
        if(!raw||!gated){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
        for(size_t j=0;j<5;++j){
            auto* a=cJSON_CreateNumber(r.comparison_raw_l[j]);
            auto* b=cJSON_CreateNumber(r.comparison_gated_l[j]);
            if(!a||!b){cJSON_Delete(a);cJSON_Delete(b);cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
            cJSON_AddItemToArray(raw,a);cJSON_AddItemToArray(gated,b);
        }
    }
    // Never advance a tablet cursor over a partially serialized page.
    cJSON_AddNumberToObject(root,"record_count",page.count);
    return send_archive_json(req,200,root);
}

static esp_err_t handler_raw_archive_info(httpd_req_t* req) {
    auto* root=archive_metadata(ciq::raw_archive_info());
    if(root)cJSON_AddStringToObject(root,"stream","raw_sensor");
    return send_archive_json(req,200,root);
}
static esp_err_t handler_raw_archive_page(httpd_req_t* req) {
    char query[128]{},boot[33]{},cursor[24]{},limit_text[8]{};
    uint64_t after=0,limit=16;
    const auto n=httpd_req_get_url_query_len(req);
    if(n) {
        if(n>=sizeof(query)||httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)
            return send_json_response(req,400,"{\"error\":\"invalid query\"}");
        auto get=[&](const char* k,char* dest,size_t size) {
            return httpd_query_key_value(query,k,dest,size);
        };
        auto e=get("boot_id",boot,sizeof(boot));
        if(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND)return send_json_response(req,400,"{\"error\":\"invalid boot_id\"}");
        e=get("after",cursor,sizeof(cursor));
        if((e==ESP_OK&&!parse_u64(cursor,after))||(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND))
            return send_json_response(req,400,"{\"error\":\"invalid cursor\"}");
        e=get("limit",limit_text,sizeof(limit_text));
        if((e==ESP_OK&&!parse_u64(limit_text,limit))||(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND))
            return send_json_response(req,400,"{\"error\":\"invalid limit\"}");
    }
    if(!limit||limit>ciq::archive_page_limit)
        return send_json_response(req,400,"{\"error\":\"limit must be 1 to 32\"}");
    std::unique_ptr<ciq::RawRing::Entry[]> entries(new(std::nothrow) ciq::RawRing::Entry[limit]);
    if(!entries)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    ciq::ArchiveInfo info;ciq::RawRing::Page page;
    const auto status=ciq::raw_archive_read(boot,after,entries.get(),static_cast<size_t>(limit),info,page);
    if(status==ciq::ArchiveRead::unavailable||status==ciq::ArchiveRead::busy)
        return send_json_response(req,503,"{\"error\":\"archive unavailable or busy\"}");
    auto* root=archive_metadata(info);
    if(!root)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    if(status!=ciq::ArchiveRead::ok){
        cJSON_AddStringToObject(root,"error",status==ciq::ArchiveRead::wrong_boot?"boot_changed":"invalid_cursor");
        return send_archive_json(req,409,root);
    }
    cJSON_AddStringToObject(root,"stream","raw_sensor");
    add_u64(root,"lost",page.lost);add_u64(root,"next_cursor",page.next_cursor);
    cJSON_AddBoolToObject(root,"more",page.next_cursor<page.newest);
    auto* array=cJSON_AddArrayToObject(root,"records");
    if(!array){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
    for(size_t i=0;i<page.count;++i){
        const auto& entry=entries[i];const auto& r=entry.value;
        auto* o=cJSON_CreateObject();
        if(!o){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
        cJSON_AddItemToArray(array,o);
        char rom[17];
        for(size_t j=0;j<8;++j)snprintf(rom+j*2,3,"%02X",static_cast<unsigned>(r.rom[j]));
        // Fail the whole page if any required field cannot be allocated.
        char seq[24],conversion[24],read[24];
        snprintf(seq,sizeof(seq),"%llu",static_cast<unsigned long long>(entry.seq));
        snprintf(conversion,sizeof(conversion),"%llu",static_cast<unsigned long long>(r.conversion_ms));
        snprintf(read,sizeof(read),"%llu",static_cast<unsigned long long>(r.read_ms));
        if(!cJSON_AddStringToObject(o,"seq",seq)||
           !cJSON_AddStringToObject(o,"conversion_ms",conversion)||
           !cJSON_AddStringToObject(o,"read_ms",read)||
           !cJSON_AddStringToObject(o,"rom",rom)||
           !cJSON_AddNumberToObject(o,"sensor_revision",r.sensor_revision)||
           !cJSON_AddNumberToObject(o,"role",r.role)||
           !cJSON_AddNumberToObject(o,"interval_ms",r.interval_ms)||
           !cJSON_AddNumberToObject(o,"quality",static_cast<unsigned>(r.quality))||
           !cJSON_AddNumberToObject(o,"flags",r.flags)||
           !cJSON_AddNumberToObject(o,"offset_c",r.offset_c)||
           !(r.quality==ciq::RawQuality::valid?cJSON_AddNumberToObject(o,"raw_c",r.raw_c):cJSON_AddNullToObject(o,"raw_c"))) {
            cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
        }
    }
    // Never advance a tablet cursor over a partially serialized page.
    cJSON_AddNumberToObject(root,"record_count",page.count);
    return send_archive_json(req,200,root);
}



// Bench commissioning only. A physical BOOT hold creates a fresh token
// printed on the serial console. TLS/persistent owner credentials are pending.
static bool commissioning_token(httpd_req_t* req,char (&token)[33]) {
    char authorization[40]{};
    if(httpd_req_get_hdr_value_str(req,"Authorization",authorization,sizeof(authorization))!=ESP_OK)
        return false;
    if(strncmp(authorization,"Bearer ",7)!=0||strlen(authorization)!=39)return false;
    memcpy(token,authorization+7,32);token[32]=0;
    return ciq::commissioning_authorized(token);
}
static esp_err_t commissioning_denied(httpd_req_t* req) {
    return send_json_response(req,403,"{\"error\":\"commissioning token required or expired\"}");
}
static esp_err_t handler_commissioning_status(httpd_req_t* req) {
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    char token[33]{};
    if(commissioning_token(req,token))
        return send_json_response(req,200,"{\"open\":true,\"authorized\":true,\"mode\":\"physical_bench\"}");
    return send_json_response(req,200,ciq::commissioning_is_open()?
        "{\"open\":true,\"authorized\":false,\"mode\":\"physical_bench\"}":"{\"open\":false,\"authorized\":false,\"mode\":\"physical_bench\"}");
}
static esp_err_t handler_commissioning_request(httpd_req_t* req) {
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    // Custom header prevents ordinary cross-site form posts. Do not expose
    // this route to the internet; local HTTP is not confidential.
    char intent[16]{};
    if(req->content_len||httpd_req_get_hdr_value_str(req,"X-CIQ-Intent",intent,sizeof(intent))!=ESP_OK||
       strcmp(intent,"commission")!=0)
        return send_json_response(req,400,"{\"error\":\"invalid request\"}");
    char token[33]{};
    if(!ciq::commissioning_request(token))
        return send_json_response(req,409,"{\"error\":\"another request or session is active\"}");
    char body[100];snprintf(body,sizeof(body),"{\"token\":\"%s\",\"expires_ms\":60000}",token);
    return send_json_response(req,200,body);
}
static esp_err_t handler_commissioning_close(httpd_req_t* req) {
    char token[33]{};
    if(!commissioning_token(req,token))return commissioning_denied(req);
    ciq::commissioning_close();
    return send_json_response(req,200,"{\"ok\":true}");
}
static esp_err_t handler_commissioning_rescan(httpd_req_t* req) {
    char token[33]{};
    if(!commissioning_token(req,token))return commissioning_denied(req);
    sensors_rescan();
    return send_json_response(req,200,"{\"ok\":true,\"queued\":true}");
}
static int hex_value(char c) {
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    if(c>='A'&&c<='F')return c-'A'+10;
    return -1;
}
static bool parse_rom(const char* s,ciq::Rom& rom) {
    if(!s||strlen(s)!=16)return false;
    for(size_t i=0;i<8;++i) {
        const int a=hex_value(s[2*i]),b=hex_value(s[2*i+1]);
        if(a<0||b<0)return false;
        rom[i]=static_cast<uint8_t>((a<<4)|b);
    }
    return ciq::valid_rom(rom);
}
static bool json_u32(cJSON* j,uint32_t& n) {
    if(!cJSON_IsNumber(j)||!std::isfinite(j->valuedouble)||j->valuedouble<0||
       j->valuedouble>UINT32_MAX||std::floor(j->valuedouble)!=j->valuedouble)return false;
    n=static_cast<uint32_t>(j->valuedouble);return true;
}
static esp_err_t handler_sensor_assign(httpd_req_t* req) {
    char token[33]{};
    if(!commissioning_token(req,token))return commissioning_denied(req);
    if(req->content_len==0||req->content_len>1024)
        return send_json_response(req,400,"{\"error\":\"invalid body size\"}");
    std::unique_ptr<char[]> body(new(std::nothrow) char[req->content_len+1]);
    if(!body)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    size_t received=0;
    while(received<req->content_len) {
        const int n=httpd_req_recv(req,body.get()+received,req->content_len-received);
        if(n<=0)return send_json_response(req,400,"{\"error\":\"incomplete body\"}");
        received+=static_cast<size_t>(n);
    }
    if(memchr(body.get(),0,received))return send_json_response(req,400,"{\"error\":\"embedded NUL\"}");
    body[received]=0;
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(body.get(),nullptr,1),&cJSON_Delete);
    if(!cJSON_IsObject(root.get()))return send_json_response(req,400,"{\"error\":\"invalid JSON object\"}");
    const char* keys[]={"rom","role","expected_revision","name","location","enabled","logging","offset_c","interval_ms"};
    // Reject extra or duplicate keys rather than silently interpreting ambiguous requests.
    unsigned seen=0;
    for(auto* j=root->child;j;j=j->next) {
        size_t k=0;while(k<9&&(!j->string||strcmp(j->string,keys[k])!=0))++k;
        if(k==9||(seen&(1u<<k)))return send_json_response(req,400,"{\"error\":\"unknown or duplicate field\"}");
        seen|=1u<<k;
    }
    if(seen!=511)return send_json_response(req,400,"{\"error\":\"missing field\"}");
    auto field=[&](const char* k){return cJSON_GetObjectItemCaseSensitive(root.get(),k);};
    auto *id=field("rom"),*role=field("role"),*name=field("name"),*location=field("location"),
         *enabled=field("enabled"),*logging=field("logging"),*offset=field("offset_c");
    ciq::Rom rom{};uint32_t rev=0,interval=0;
    const char* roles[]={"unassigned","hot_outlet","cylinder_inlet","mains_supply","tundish",
        "cylinder_upper","cylinder_middle","cylinder_lower","pre_nrv","post_nrv","ambient",
        "tap_hot","tap_cold","waste_trap","custom"};
    unsigned ri=0;
    if(cJSON_IsString(role))while(ri<15&&strcmp(role->valuestring,roles[ri])!=0)++ri;
    else ri=15;
    if(!cJSON_IsString(id)||!parse_rom(id->valuestring,rom)||ri==15||
       !json_u32(field("expected_revision"),rev)||rev==UINT32_MAX||
       !json_u32(field("interval_ms"),interval)||interval<1000||interval>3600000||
       !cJSON_IsString(name)||!cJSON_IsString(location)||strlen(name->valuestring)>=32||strlen(location->valuestring)>=32||
       !cJSON_IsBool(enabled)||!cJSON_IsBool(logging)||!cJSON_IsNumber(offset)||
       !std::isfinite(offset->valuedouble)||std::fabs(offset->valuedouble)>10)
        return send_json_response(req,400,"{\"error\":\"invalid sensor configuration\"}");
    // Check expiry again after reading/parsing the body.
    if(!ciq::commissioning_authorized(token))return commissioning_denied(req);
    const auto err=ciq::sensors_registry_assign(rom,static_cast<ciq::Role>(ri),rev,
        name->valuestring,location->valuestring,cJSON_IsTrue(enabled),cJSON_IsTrue(logging),
        offset->valuedouble,interval);
    if(err==ESP_ERR_INVALID_STATE)return send_json_response(req,409,"{\"error\":\"revision conflict or registry locked\"}");
    if(err==ESP_ERR_INVALID_ARG)return send_json_response(req,400,"{\"error\":\"unknown ROM, role conflict or invalid interval\"}");
    if(err!=ESP_OK)return send_json_response(req,503,"{\"error\":\"configuration save failed\"}");
    char response[64];snprintf(response,sizeof(response),"{\"ok\":true,\"revision\":%lu}",static_cast<unsigned long>(rev+1));
    return send_json_response(req,200,response);
}


// Explicit research role transaction. UART carries no HTTP bearer token;
// the S3 is responsible for physical-session authorization.
static esp_err_t handler_zigbee_roles(httpd_req_t* req) {
    int status=503;char* response=nullptr;
    bool got=false;
    if(req->method==HTTP_GET) {
        got=uart_bridge_request_c6("GET","/research/roles","",&status,&response);
    } else {
        char token[33]{};
        if(!commissioning_token(req,token))return commissioning_denied(req);
        if(!req->content_len||req->content_len>512)
            return send_json_response(req,400,"{\"error\":\"invalid body size\"}");
        char body[513]{};
        size_t received=0;
        while(received<req->content_len) {
            const int n=httpd_req_recv(req,body+received,req->content_len-received);
            if(n<=0)return send_json_response(req,400,"{\"error\":\"incomplete body\"}");
            received+=static_cast<size_t>(n);
        }
        if(memchr(body,0,received))return send_json_response(req,400,"{\"error\":\"embedded NUL\"}");
        body[received]=0;
        if(!ciq::commissioning_authorized(token))return commissioning_denied(req);
        got=uart_bridge_commission_c6("/research/roles",body,&status,&response);
    }
    const auto result=send_json_response(req,got&&response?status:status==504?504:503,
        got&&response?response:"{\"error\":\"coordinator response unavailable; reread roles before retrying\"}");
    free(response);return result;
}
static esp_err_t handler_zigbee_join_status(httpd_req_t* req) {
    int status=503;char* response=nullptr;
    const bool got=uart_bridge_request_c6("GET","/research/join","",&status,&response);
    const auto result=send_json_response(req,got&&response?status:503,
        got&&response?response:"{\"error\":\"coordinator response unavailable\"}");
    free(response);return result;
}

// Research sensor inventory (LAN HTTP only, read-only).
// Paginated to keep JSON response and heap bounded. No mutation is exposed here.
static esp_err_t handler_get_research_sensors(httpd_req_t* req) {
    ESP_LOGI(TAG,"HTTP sensor registry request");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    size_t offset=0;
    char query[64],value[12];
    const auto len=httpd_req_get_url_query_len(req);
    if(len) {
        if(len>=sizeof(query)||httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)
            return send_json_response(req,400,"{\"error\":\"invalid query\"}");
        if(httpd_query_key_value(query,"offset",value,sizeof(value))==ESP_OK) {
            char* end=nullptr; const auto n=strtoul(value,&end,10);
            if(end==value||*end||n>ciq::registry_capacity)
                return send_json_response(req,400,"{\"error\":\"invalid offset\"}");
            offset=static_cast<size_t>(n);
        }
    }
    std::unique_ptr<ciq::SensorRegistry> reg(new(std::nothrow) ciq::SensorRegistry);
    uint32_t rev=0;bool storage=false,bus=false;
    if(!reg||!ciq::sensors_registry_snapshot(*reg,rev,storage,bus))
        return send_json_response(req,503,"{\"error\":\"registry unavailable\"}");
    const char* roles[]={"unassigned","hot_outlet","cylinder_inlet","mains_supply","tundish",
        "cylinder_upper","cylinder_middle","cylinder_lower","pre_nrv","post_nrv","ambient",
        "tap_hot","tap_cold","waste_trap","custom"};
    const char* qualities[]={"missing","awaiting_sample","valid","stale","crc_error","disabled","invalid"};
    const uint64_t now=static_cast<uint64_t>(esp_timer_get_time()/1000);
    cJSON* root=cJSON_CreateObject();
    cJSON* entries=cJSON_CreateArray();
    if(!root||!entries) {
        cJSON_Delete(root);cJSON_Delete(entries);
        return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    }
    cJSON_AddNumberToObject(root,"v",1);
    cJSON_AddNumberToObject(root,"revision",rev);
    cJSON_AddBoolToObject(root,"storage_ok",storage);
    cJSON_AddBoolToObject(root,"bus_ok",bus);
    const auto live=calc_get();
    cJSON_AddStringToObject(root,"leak_status",live.leak_known?(live.leak_wet?"wet":"dry_input"):"unknown");
    cJSON_AddNumberToObject(root,"capacity",ciq::registry_capacity);
    cJSON_AddNumberToObject(root,"count",reg->count());
    cJSON_AddNumberToObject(root,"offset",offset);
    const auto last=std::min(reg->count(),offset+size_t(8));
    if(last<reg->count())cJSON_AddNumberToObject(root,"next_offset",last);
    else cJSON_AddNullToObject(root,"next_offset");
    cJSON_AddItemToObject(root,"sensors",entries);
    for(size_t i=offset;i<last;++i) {
        const auto& s=*reg->at(i);
        auto* item=cJSON_CreateObject();
        if(!item){cJSON_Delete(root);return send_json_response(req,503,"{\"error\":\"allocation failed\"}");}
        char rom[17]; for(size_t j=0;j<8;++j)snprintf(rom+j*2,3,"%02X",static_cast<unsigned>(s.rom[j]));
        cJSON_AddStringToObject(item,"rom",rom);
        cJSON_AddStringToObject(item,"role",roles[static_cast<unsigned>(s.role)]);
        cJSON_AddStringToObject(item,"name",s.name.data());
        cJSON_AddStringToObject(item,"location",s.location.data());
        cJSON_AddBoolToObject(item,"present",s.present&&bus);
        cJSON_AddBoolToObject(item,"enabled",s.enabled);
        cJSON_AddBoolToObject(item,"logging",s.logging);
        cJSON_AddNumberToObject(item,"offset_c",s.offset_c);
        cJSON_AddNumberToObject(item,"interval_ms",s.interval_ms);
        cJSON_AddNumberToObject(item,"errors",s.errors);
        const auto q=bus?ciq::SensorRegistry::quality(s,now,std::max<uint64_t>(3000,uint64_t(s.interval_ms)*3)):ciq::Quality::invalid;
        cJSON_AddStringToObject(item,"quality",qualities[static_cast<unsigned>(q)]);
        if(q==ciq::Quality::valid) {
            cJSON_AddNumberToObject(item,"raw_c",s.raw_c);
            cJSON_AddNumberToObject(item,"temperature_c",s.raw_c+s.offset_c);
        } else {cJSON_AddNullToObject(item,"raw_c");cJSON_AddNullToObject(item,"temperature_c");}
        if(s.has_sample&&now>=s.sample_ms) {
            char ts[24];snprintf(ts,sizeof(ts),"%llu",static_cast<unsigned long long>(s.sample_ms));
            cJSON_AddStringToObject(item,"sample_mono_ms",ts);
            cJSON_AddNumberToObject(item,"age_ms",static_cast<double>(now-s.sample_ms));
        } else {cJSON_AddNullToObject(item,"sample_mono_ms");cJSON_AddNullToObject(item,"age_ms");}
        cJSON_AddItemToArray(entries,item);
    }
    char* out=cJSON_PrintUnformatted(root);cJSON_Delete(root);
    if(!out)return send_json_response(req,503,"{\"error\":\"allocation failed\"}");
    auto result=send_json_response(req,200,out);free(out);return result;
}

// ── V1 Compat: GET /sensor/<name> ──────────────────────────────
static esp_err_t handler_sensor_v1(httpd_req_t *req)
{
    return dispatch_local_s3(req, "GET", req->uri);
}

// ── V2 GET Handlers ────────────────────────────────────────────
static esp_err_t handler_get_sensors(httpd_req_t *req)    { return dispatch_local_s3(req, "GET", "/sensors"); }
static esp_err_t handler_get_sensor_map(httpd_req_t *req) { return dispatch_local_s3(req, "GET", "/sensors/map"); }
static esp_err_t handler_get_state(httpd_req_t *req)      { return dispatch_local_s3(req, "GET", "/state"); }
static esp_err_t handler_get_profiles(httpd_req_t *req) { return dispatch_local_s3(req, "GET", "/profiles"); }
static esp_err_t handler_get_wizard(httpd_req_t *req)   { return dispatch_local_s3(req, "GET", "/wizard"); }
static esp_err_t handler_get_energy(httpd_req_t *req)   { return dispatch_local_s3(req, "GET", "/energy"); }
static esp_err_t handler_get_presets(httpd_req_t *req)  { return dispatch_local_s3(req, "GET", req->uri); }

// ── V2 POST Handlers ───────────────────────────────────────────
static esp_err_t handler_post_profile(httpd_req_t *req)         { return dispatch_local_s3(req, "POST", req->uri); }
static esp_err_t handler_post_active_profile(httpd_req_t *req)  { return dispatch_local_s3(req, "POST", "/active_profile"); }
static esp_err_t handler_post_preset(httpd_req_t *req)          { return dispatch_local_s3(req, "POST", req->uri); }
static esp_err_t handler_post_wizard_step(httpd_req_t *req)     { return dispatch_local_s3(req, "POST", "/wizard/step"); }
static esp_err_t handler_post_wizard_complete(httpd_req_t *req) { return dispatch_local_s3(req, "POST", "/wizard/complete"); }
static esp_err_t handler_post_cal_cold(httpd_req_t *req)        { return dispatch_local_s3(req, "POST", "/calibrate/cold"); }
static esp_err_t handler_post_cal_hot(httpd_req_t *req)         { return dispatch_local_s3(req, "POST", "/calibrate/hot"); }
static esp_err_t handler_post_cal_post_draw(httpd_req_t *req)   { return dispatch_local_s3(req, "POST", "/calibrate/post_draw"); }
static esp_err_t handler_post_energy(httpd_req_t *req)          { return dispatch_local_s3(req, "POST", "/energy"); }
static esp_err_t handler_post_sensor_rescan(httpd_req_t *req)   { return dispatch_local_s3(req, "POST", "/sensors/rescan"); }
static esp_err_t handler_post_sensor_swap(httpd_req_t *req)     { return dispatch_local_s3(req, "POST", "/sensors/swap"); }
static esp_err_t handler_post_sensor_gpio(httpd_req_t *req)     { return dispatch_local_s3(req, "POST", "/sensors/gpio"); }

// ── Switch Control (Forwarded to C6 via UART) ─────────────────
static esp_err_t handler_get_switches(httpd_req_t *req)
{
    int status = 503;
    char *body = NULL;
    if (uart_bridge_request_c6("GET", "/switches", "", &status, &body) && body) {
        esp_err_t err = send_json_response(req, status, body);
        free(body);
        return err;
    }
    return send_json_response(req,503,"{\"coordinator_online\":false,\"error\":\"switch state unavailable\"}");
}

static esp_err_t forward_switch_request(httpd_req_t *req, const char *method)
{
    char *req_body = read_req_body(req);
    int status = 503;
    char *resp_body = NULL;

    bool ok = uart_bridge_request_c6(method, req->uri, req_body ? req_body : "", &status, &resp_body);
    if (req_body) free(req_body);

    if (ok && resp_body) {
        esp_err_t err = send_json_response(req, status, resp_body);
        free(resp_body);
        return err;
    }

    return send_json_response(req, 503, "{\"ok\":false,\"error\":\"Zigbee coordinator offline\"}");
}

static esp_err_t handler_switch_top_on(httpd_req_t *req)     { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_top_off(httpd_req_t *req)    { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_bottom_on(httpd_req_t *req)  { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_bottom_off(httpd_req_t *req) { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_shower_on(httpd_req_t *req)  { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_shower_off(httpd_req_t *req) { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_bath_on(httpd_req_t *req)    { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_bath_off(httpd_req_t *req)   { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_pair(httpd_req_t *req)       { return forward_switch_request(req, "POST"); }
static esp_err_t handler_get_zigbee_devices(httpd_req_t *req) { return forward_switch_request(req,"GET"); }
static esp_err_t handler_get_pair_state(httpd_req_t *req)    { return forward_switch_request(req, "GET");  }
static esp_err_t handler_switch_clear(httpd_req_t *req)      { return forward_switch_request(req, "POST"); }
static esp_err_t handler_switch_post_wildcard(httpd_req_t *req) { return forward_switch_request(req, "POST"); }

// ── Web Dashboard Handlers ─────────────────────────────────────
static esp_err_t handler_health(httpd_req_t *req){
    // Independent of cJSON, C6 and registry locks.
    char body[256];
    constexpr uint32_t internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    const auto* app=esp_app_get_description();
    const int n=snprintf(body,sizeof(body),
        "CylinderIQ Research Edition\nfirmware=%s\nuptime_ms=%llu\ninternal_free=%u\ninternal_largest=%u\ninternal_min_free=%u\npsram_free=%u\n",
        app->version,static_cast<unsigned long long>(esp_timer_get_time()/1000),
        unsigned(heap_caps_get_free_size(internal)),unsigned(heap_caps_get_largest_free_block(internal)),
        unsigned(heap_caps_get_minimum_free_size(internal)),unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)));
    httpd_resp_set_type(req,"text/plain");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(n<0||static_cast<size_t>(n)>=sizeof(body))return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"health formatting failed");
    const auto e=httpd_resp_send(req,body,n);
    ESP_LOGI(TAG,"HTTP /health send=%s internal_free=%u",esp_err_to_name(e),unsigned(heap_caps_get_free_size(internal)));
    return e;
}
static esp_err_t handler_get_dashboard(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const char *html = get_dashboard_html();
    const auto e=httpd_resp_send(req, html, strlen(html));
    ESP_LOGI(TAG,"HTTP dashboard send=%s",esp_err_to_name(e));
    return e;
}

static esp_err_t handler_post_wifi_connect(httpd_req_t *req)
{
    char token[33]{};
    if(!commissioning_token(req,token))return commissioning_denied(req);
    char *body = read_req_body(req);
    if (!body) {
        return send_json_response(req, 400, "{\"error\":\"missing body\"}");
    }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) {
        return send_json_response(req, 400, "{\"error\":\"invalid json\"}");
    }
    cJSON *j_ssid = cJSON_GetObjectItem(root, "ssid");
    cJSON *j_pass = cJSON_GetObjectItem(root, "password");
    if (!j_ssid || !cJSON_IsString(j_ssid)) {
        cJSON_Delete(root);
        return send_json_response(req, 400, "{\"error\":\"missing ssid\"}");
    }
    const char *ssid = j_ssid->valuestring;
    const char *pass = (j_pass && cJSON_IsString(j_pass)) ? j_pass->valuestring : "";

    if(!ciq::commissioning_authorized(token)){cJSON_Delete(root);return commissioning_denied(req);}
    const auto result=wifi_connect_sta(ssid,pass);
    cJSON_Delete(root);
    if(result!=ESP_OK){
        char response[128];
        snprintf(response,sizeof(response),"{\"error\":\"%s\"}",esp_err_to_name(result));
        return send_json_response(req,result==ESP_ERR_INVALID_ARG?400:503,response);
    }
    return send_json_response(req,200,"{\"ok\":true,\"message\":\"connection requested; see /wifi/status\"}");
}

static esp_err_t handler_wifi_status(httpd_req_t* req){
    const auto w=wifi_get_status();
    auto* j=cJSON_CreateObject();
    if(!j)return send_json_response(req,503,"{}");
    cJSON_AddBoolToObject(j,"configured",w.configured);
    cJSON_AddBoolToObject(j,"associated",w.associated);
    cJSON_AddBoolToObject(j,"has_ip",w.has_ip);
    cJSON_AddStringToObject(j,"ssid",w.ssid);
    cJSON_AddStringToObject(j,"mac",w.mac);
    if(w.has_ip)cJSON_AddStringToObject(j,"ip",w.ip);
    else cJSON_AddNullToObject(j,"ip");
    cJSON_AddNumberToObject(j,"mode",w.mode);
    if(w.associated){
        cJSON_AddNumberToObject(j,"rssi",w.rssi);
        cJSON_AddNumberToObject(j,"channel",w.channel);
    }else{
        cJSON_AddNullToObject(j,"rssi");cJSON_AddNullToObject(j,"channel");
    }
    cJSON_AddNumberToObject(j,"disconnect_reason",w.disconnect_reason);
    cJSON_AddNumberToObject(j,"disconnect_count",w.disconnect_count);
    cJSON_AddStringToObject(j,"last_connect_error",esp_err_to_name(w.last_connect_error));
    char* body=cJSON_PrintUnformatted(j);cJSON_Delete(j);
    if(!body)return send_json_response(req,503,"{}");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const auto result=send_json_response(req,200,body);free(body);return result;
}
// ── Route Table ────────────────────────────────────────────────
static void diagnostic_archive(cJSON* parent,const char* key,const ciq::ArchiveInfo& a){
    auto* obj=cJSON_AddObjectToObject(parent,key);if(!obj)return;
    cJSON_AddBoolToObject(obj,"available",a.available);
    cJSON_AddStringToObject(obj,"boot_id",a.boot_id);
    cJSON_AddNumberToObject(obj,"capacity",a.capacity);
    cJSON_AddNumberToObject(obj,"allocated_bytes",a.allocated_bytes);
    ciqdiag::add_u64(obj,"oldest",a.oldest);ciqdiag::add_u64(obj,"newest",a.newest);
    ciqdiag::add_u64(obj,"overwritten",a.overwritten);ciqdiag::add_u64(obj,"dropped",a.dropped);
}
static esp_err_t handler_diagnostics_s3(httpd_req_t* req){
    ESP_LOGI(TAG,"HTTP S3 diagnostics request");
    auto* obj=ciqdiag::snapshot("ciq-s3",true);
    if(!obj)return send_json_response(req,503,"{}");
    diagnostic_archive(obj,"archive",ciq::archive_info());
    diagnostic_archive(obj,"raw",ciq::raw_archive_info());
    auto* events=ciq::tap_event_status();if(events)cJSON_AddItemToObject(obj,"tap_events",events);
    auto* raw=ciq::tap_raw_archive_status();if(raw)cJSON_AddItemToObject(obj,"tap_raw",raw);
    auto* meter=ciq::meter_archive_status();if(meter)cJSON_AddItemToObject(obj,"meter_raw",meter);
    auto* spool=ciq::spool_status();if(spool)cJSON_AddItemToObject(obj,"spool",spool);
    auto* health=cJSON_AddObjectToObject(obj,"sensor_health");
    if(health){
        const auto calc=calc_get();
        cJSON_AddBoolToObject(health,"calculation_initialized",calc.initialized);
        cJSON_AddBoolToObject(health,"calculation_valid",calc.valid);
        cJSON_AddBoolToObject(health,"held",calc.held);
        cJSON_AddBoolToObject(health,"flow_known",calc.flow_known);
        if(calc.flow_raw_samples)cJSON_AddNumberToObject(health,"flow_raw_level",calc.flow_raw_high?1:0);
        else cJSON_AddNullToObject(health,"flow_raw_level");
        ciqdiag::add_u64(health,"flow_raw_samples",calc.flow_raw_samples);
        ciqdiag::add_u64(health,"flow_raw_edges",calc.flow_raw_edges);
        ciqdiag::add_u64(health,"flow_sequence",calc.flow_sequence);
        cJSON_AddBoolToObject(health,"leak_known",calc.leak_known);
        if(calc.leak_known)cJSON_AddBoolToObject(health,"leak_wet",calc.leak_wet);
        else cJSON_AddNullToObject(health,"leak_wet");
        ciqdiag::add_u64(health,"sample_ms",calc.sample_ms);
        auto registry=std::unique_ptr<ciq::SensorRegistry>(new(std::nothrow) ciq::SensorRegistry);
        uint32_t revision=0;bool storage_ok=false,bus_ok=false;
        const bool known=registry&&ciq::sensors_registry_snapshot(*registry,revision,storage_ok,bus_ok);
        cJSON_AddBoolToObject(health,"registry_available",known);
        if(known){
            cJSON_AddNumberToObject(health,"registry_count",registry->count());
            cJSON_AddNumberToObject(health,"registry_revision",revision);
            cJSON_AddBoolToObject(health,"registry_storage_ok",storage_ok);
            cJSON_AddBoolToObject(health,"bus_ok",bus_ok);
        }
    }
    char* body=cJSON_PrintUnformatted(obj);cJSON_Delete(obj);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const auto e=send_json_response(req,body?200:503,body);free(body);return e;
}
static esp_err_t handler_diagnostics_c6(httpd_req_t* req){
    char* body=nullptr;int status=503;
    const bool received=uart_bridge_request_c6("GET","/research/diagnostics","",&status,&body);
    // A timeout is not a stale healthy snapshot.
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const auto e=received&&status==200&&body?send_json_response(req,200,body):
        send_json_response(req,503,"{\"target\":\"ciq-c6\",\"available\":false,\"error\":\"diagnostic_unavailable\"}");
    free(body);return e;
}

static esp_err_t handler_tap_event_page(httpd_req_t* req){
    unsigned after=0,limit=16;char query[128]{},value[20]{},ledger_id[33]{};
    if(httpd_req_get_url_query_len(req)){
        if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)return send_json_response(req,400,"{}");
        const auto parse=[&](const char* key,unsigned& out,unsigned max){
            const auto e=httpd_query_key_value(query,key,value,sizeof(value));
            if(e==ESP_ERR_NOT_FOUND)return true;
            if(e!=ESP_OK||!value[0])return false;
            unsigned v=0;for(const char* p=value;*p;++p){
                if(*p<'0'||*p>'9'||v>max/10)return false;
                v=v*10+unsigned(*p-'0');if(v>max)return false;
            }
            out=v;return true;
        };
        if(!parse("after",after,ciq::TapEventLedger::capacity)||!parse("limit",limit,16)||!limit)return send_json_response(req,400,"{}");
    }
    if(httpd_req_get_url_query_len(req)){
        const auto e=httpd_query_key_value(query,"ledger_id",ledger_id,sizeof(ledger_id));
        if(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND)return send_json_response(req,400,"{}");
        if(e==ESP_OK&&std::strlen(ledger_id)!=32)return send_json_response(req,400,"{}");
    }
    auto* obj=ciq::tap_event_page(ledger_id,after,limit);
    if(!obj)return send_json_response(req,503,"{}");
    int status=cJSON_IsTrue(cJSON_GetObjectItem(obj,"cursor_valid"))?200:409;
    char* body=cJSON_PrintUnformatted(obj);cJSON_Delete(obj);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    auto e=send_json_response(req,body?status:503,body);free(body);return e;
}
static esp_err_t handler_clock_archive(httpd_req_t* req){
    char query[128]{},boot[33]{},value[24]{};
    uint64_t after=0,limit=16;
    if(httpd_req_get_url_query_len(req)){
        if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)return send_json_response(req,400,"{}");
        auto parse=[&](const char* key,uint64_t& out){
            const auto e=httpd_query_key_value(query,key,value,sizeof(value));
            if(e==ESP_ERR_NOT_FOUND)return true;
            if(e!=ESP_OK||!value[0])return false;
            uint64_t n=0;for(const char* p=value;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
            out=n;return true;
        };
        const auto e=httpd_query_key_value(query,"boot_id",boot,sizeof(boot));
        if(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND)return send_json_response(req,400,"{}");
        if(!parse("after",after)||!parse("limit",limit)||!limit||limit>16)return send_json_response(req,400,"{}");
    }
    auto* o=req->user_ctx==reinterpret_cast<void*>(2)?ciq::meter_archive_page(boot,after,unsigned(limit)):
        req->user_ctx?ciq::tap_raw_archive_page(boot,after,unsigned(limit)):ciq::clock_archive_page(boot,after,unsigned(limit));if(!o)return send_json_response(req,503,"{}");
    const int status=cJSON_IsTrue(cJSON_GetObjectItem(o,"cursor_valid"))?200:409;
    char* body=cJSON_PrintUnformatted(o);cJSON_Delete(o);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const auto e=send_json_response(req,body?status:503,body);free(body);return e;
}
static esp_err_t handler_clock_align(httpd_req_t* req){
    char query[192]{},boot[33]{},ieee[17]{},value[24]{};
    if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)return send_json_response(req,400,"{}");
    auto parse=[&](const char* key,uint64_t& out){
        if(httpd_query_key_value(query,key,value,sizeof(value))!=ESP_OK||!value[0])return false;
        uint64_t n=0;for(const char* p=value;*p;++p){if(*p<'0'||*p>'9'||n>(UINT64_MAX-unsigned(*p-'0'))/10)return false;n=n*10+unsigned(*p-'0');}
        out=n;return true;
    };
    uint64_t remote_boot=0,remote_ms=0;
    if(httpd_query_key_value(query,"boot_id",boot,sizeof(boot))!=ESP_OK||std::strlen(boot)!=32||
       !parse("remote_boot",remote_boot)||!remote_boot||!parse("remote_ms",remote_ms)||remote_ms>uint64_t(INT64_MAX)/2)
        return send_json_response(req,400,"{}");
    auto hex=[](const char* str){for(const char* p=str;*p;++p)if(!((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')))return false;return true;};
    const auto e=httpd_query_key_value(query,"ieee_wire",ieee,sizeof(ieee));
    if(!hex(boot)||(e!=ESP_OK&&e!=ESP_ERR_NOT_FOUND)||(e==ESP_OK&&(std::strlen(ieee)!=16||!hex(ieee))))return send_json_response(req,400,"{}");
    auto* o=ciq::clock_alignment_json(boot,ieee,remote_boot,remote_ms);
    if(!o)return send_json_response(req,503,"{}");
    char* body=cJSON_PrintUnformatted(o);cJSON_Delete(o);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    const auto result=send_json_response(req,body?200:503,body);free(body);return result;
}
static esp_err_t handler_calibration_write(httpd_req_t* req){
    char token[33]{};if(!commissioning_token(req,token))return commissioning_denied(req);
    if(!req->content_len||req->content_len>1024)return send_json_response(req,400,"{}");
    std::unique_ptr<char[]> body(new(std::nothrow) char[req->content_len+1]);if(!body)return send_json_response(req,503,"{}");
    size_t n=0;while(n<req->content_len){const int r=httpd_req_recv(req,body.get()+n,req->content_len-n);if(r<=0)return send_json_response(req,400,"{}");n+=size_t(r);}
    if(memchr(body.get(),0,n))return send_json_response(req,400,"{}");
    body[n]=0;std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(body.get(),nullptr,1),&cJSON_Delete);
    if(!cJSON_IsObject(root.get()))return send_json_response(req,400,"{}");
    if(!ciq::commissioning_authorized(token))return commissioning_denied(req);
    int status=503;auto* o=ciq::calibration_request(root.get(),req->user_ctx!=nullptr,status);
    if(!o)return send_json_response(req,503,"{}");
    char* result=cJSON_PrintUnformatted(o);cJSON_Delete(o);auto e=send_json_response(req,result?status:503,result);free(result);return e;
}
static esp_err_t handler_calibration_page(httpd_req_t* req){
    char query[64]{},value[12]{};unsigned after=0,limit=8;
    if(httpd_req_get_url_query_len(req)){
        if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK)return send_json_response(req,400,"{}");
        auto parse=[&](const char* k,unsigned& out){const auto e=httpd_query_key_value(query,k,value,sizeof(value));if(e==ESP_ERR_NOT_FOUND)return true;
            if(e!=ESP_OK||!value[0])return false;
            unsigned n=0;for(const char* p=value;*p;++p){if(*p<'0'||*p>'9'||n>64)return false;n=n*10+unsigned(*p-'0');}
            if(n>64)return false;
            out=n;return true;};
        if(!parse("after",after)||!parse("limit",limit)||!limit||limit>8)return send_json_response(req,400,"{}");
    }
    auto* o=ciq::calibration_page(after,limit);if(!o)return send_json_response(req,503,"{}");
    const int status=cJSON_IsTrue(cJSON_GetObjectItem(o,"cursor_valid"))?200:409;
    char* result=cJSON_PrintUnformatted(o);cJSON_Delete(o);httpd_resp_set_hdr(req,"Cache-Control","no-store");
    auto e=send_json_response(req,result?status:503,result);free(result);return e;
}
static esp_err_t handler_thermal_analysis(httpd_req_t* req){
    char token[33]{};if(!commissioning_token(req,token))return commissioning_denied(req);
    if(!req->content_len||req->content_len>1024)return send_json_response(req,400,"{}");
    std::unique_ptr<char[]> body(new(std::nothrow) char[req->content_len+1]);if(!body)return send_json_response(req,503,"{}");
    size_t n=0;while(n<req->content_len){const int r=httpd_req_recv(req,body.get()+n,req->content_len-n);if(r<=0)return send_json_response(req,400,"{}");n+=size_t(r);}
    if(memchr(body.get(),0,n))return send_json_response(req,400,"{}");
    body[n]=0;std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(cJSON_ParseWithOpts(body.get(),nullptr,1),&cJSON_Delete);
    if(!ciq::commissioning_authorized(token))return commissioning_denied(req);
    int status=503;auto* o=req->user_ctx==reinterpret_cast<void*>(9)?ciq::spool_auth_configure(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(8)?ciq::spool_verify_receipt(root.get(),status,true):
        req->user_ctx==reinterpret_cast<void*>(7)?ciq::spool_verify_receipt(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(6)?ciq::budget_request(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(5)?ciq::standing_loss_request(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(4)?ciq::meter_interval_request(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(3)?ciq::energy_request(root.get(),status):
        req->user_ctx==reinterpret_cast<void*>(2)?ciq::fusion_request(root.get(),status):
        req->user_ctx?ciq::recovery_request(root.get(),status):ciq::thermal_analysis(root.get(),status);if(!o)return send_json_response(req,503,"{}");
    char* result=cJSON_PrintUnformatted(o);cJSON_Delete(o);httpd_resp_set_hdr(req,"Cache-Control","no-store");
    auto e=send_json_response(req,result?status:503,result);free(result);return e;
}
static esp_err_t handler_spool_info(httpd_req_t* req){
    return send_archive_json(req,200,ciq::spool_status());
}
static esp_err_t handler_spool_segment(httpd_req_t* req){
    char q[32]{},v[8]{};uint64_t slot=0;
    if(httpd_req_get_url_query_str(req,q,sizeof(q))!=ESP_OK||
       httpd_query_key_value(q,"slot",v,sizeof(v))!=ESP_OK||!parse_u64(v,slot)||slot>=1536)
        return send_json_response(req,400,"{}");
    int status=503;auto* o=ciq::spool_segment(unsigned(slot),status);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");return send_archive_json(req,status,o);
}
static esp_err_t handler_spool_inventory(httpd_req_t* req){
    char q[64]{},v[12]{};uint64_t start=0,limit=32;
    if(httpd_req_get_url_query_str(req,q,sizeof(q))!=ESP_OK||
       httpd_query_key_value(q,"start",v,sizeof(v))!=ESP_OK||!parse_u64(v,start)||start>=1536||
       httpd_query_key_value(q,"limit",v,sizeof(v))!=ESP_OK||!parse_u64(v,limit)||!limit||limit>32)
        return send_json_response(req,400,"{}");
    return send_archive_json(req,200,ciq::spool_inventory(unsigned(start),unsigned(limit)));
}
static esp_err_t handler_spool_auth_status(httpd_req_t* req){
    httpd_resp_set_hdr(req,"Cache-Control","no-store");return send_archive_json(req,200,ciq::spool_auth_status());
}
static const httpd_uri_t s_routes[] = {
    { .uri = "/health", .method = HTTP_GET, .handler = handler_health, .user_ctx = NULL },
    { .uri = "/api/v1/spool/auth", .method = HTTP_GET, .handler = handler_spool_auth_status, .user_ctx = NULL },
    { .uri = "/api/v1/spool/auth", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(9) },
    { .uri = "/api/v1/spool/auto-reclaim", .method = HTTP_POST, .handler = ciq::spool_auto_handler, .user_ctx = NULL },
    { .uri = "/api/v1/spool/inventory", .method = HTTP_GET, .handler = handler_spool_inventory, .user_ctx = NULL },
    { .uri = "/api/v1/spool/reclaim", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(8) },
    { .uri = "/api/v1/spool/verify", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(7) },
    { .uri = "/api/v1/spool/info", .method = HTTP_GET, .handler = handler_spool_info, .user_ctx = NULL },
    { .uri = "/api/v1/spool/segment", .method = HTTP_GET, .handler = handler_spool_segment, .user_ctx = NULL },
    { .uri = "/api/v1/calibration/analyse", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = NULL },
    { .uri = "/api/v1/calibration/recovery", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(1) },
    { .uri = "/api/v1/calibration/fusion", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(2) },
    { .uri = "/api/v1/calibration/energy", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(3) },
    { .uri = "/api/v1/meter/interval", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(4) },
    { .uri = "/api/v1/calibration/standing", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(5) },
    { .uri = "/api/v1/calibration/budget", .method = HTTP_POST, .handler = handler_thermal_analysis, .user_ctx = reinterpret_cast<void*>(6) },
    { .uri = "/api/v1/calibration/lock", .method = HTTP_POST, .handler = handler_calibration_write, .user_ctx = NULL },
    { .uri = "/api/v1/calibration/measure", .method = HTTP_POST, .handler = handler_calibration_write, .user_ctx = reinterpret_cast<void*>(1) },
    { .uri = "/api/v1/calibration/page", .method = HTTP_GET, .handler = handler_calibration_page, .user_ctx = NULL },
    { .uri = "/api/v1/clock/align", .method = HTTP_GET, .handler = handler_clock_align, .user_ctx = NULL },
    { .uri = "/api/v1/clock/page", .method = HTTP_GET, .handler = handler_clock_archive, .user_ctx = NULL },
    { .uri = "/api/v1/tap/raw/page", .method = HTTP_GET, .handler = handler_clock_archive, .user_ctx = reinterpret_cast<void*>(1) },
    { .uri = "/api/v1/meter/raw/page", .method = HTTP_GET, .handler = handler_clock_archive, .user_ctx = reinterpret_cast<void*>(2) },
    { .uri = "/api/v1/research/events", .method = HTTP_GET, .handler = handler_tap_event_page, .user_ctx = NULL },
    { .uri = "/api/v1/diagnostics/s3", .method = HTTP_GET, .handler = handler_diagnostics_s3, .user_ctx = NULL },
    { .uri = "/api/v1/diagnostics/c6", .method = HTTP_GET, .handler = handler_diagnostics_c6, .user_ctx = NULL },
    // Dedicated authenticated OTA routes; no generic POST forwarding.
    { .uri = "/api/v1/ota/status", .method = HTTP_GET, .handler = ciq::ota_status_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/upload", .method = HTTP_POST, .handler = ciq::ota_upload_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/activate", .method = HTTP_POST, .handler = ciq::ota_activate_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/confirm", .method = HTTP_POST, .handler = ciq::ota_confirm_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/discard", .method = HTTP_POST, .handler = ciq::ota_discard_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/tap/frame", .method = HTTP_POST, .handler = ciq::ota_tap_frame_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/c6/status", .method = HTTP_GET, .handler = ciq::ota_c6_status_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/c6/upload", .method = HTTP_POST, .handler = ciq::ota_c6_upload_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/c6/activate", .method = HTTP_POST, .handler = ciq::ota_c6_activate_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/c6/confirm", .method = HTTP_POST, .handler = ciq::ota_c6_confirm_handler, .user_ctx = NULL },
    { .uri = "/api/v1/ota/c6/discard", .method = HTTP_POST, .handler = ciq::ota_c6_discard_handler, .user_ctx = NULL },
    // Web Dashboard (GET / and GET /index.html)
    { .uri = "/",                  .method = HTTP_GET,  .handler = handler_get_dashboard,           .user_ctx = NULL },
    { .uri = "/index.html",        .method = HTTP_GET,  .handler = handler_get_dashboard,           .user_ctx = NULL },
    { .uri = "/wifi/status", .method = HTTP_GET, .handler = handler_wifi_status, .user_ctx = NULL },
    { .uri = "/wifi/connect",      .method = HTTP_POST, .handler = handler_post_wifi_connect,       .user_ctx = NULL },

    // CORS OPTIONS pre-flight
    { .uri = "/*",                 .method = HTTP_OPTIONS, .handler = handler_options,              .user_ctx = NULL },

    // Switch & Valve control (forwarded to C6 coordinator)
    { .uri = "/metering/*", .method = HTTP_GET, .handler = handler_get_zigbee_devices, .user_ctx = NULL },
    { .uri = "/tapiq/*", .method = HTTP_GET, .handler = handler_get_zigbee_devices, .user_ctx = NULL },
    { .uri = "/devices/*", .method = HTTP_GET, .handler = handler_get_zigbee_devices, .user_ctx = NULL },
    { .uri = "/switches",          .method = HTTP_GET,  .handler = handler_get_switches,            .user_ctx = NULL },
    { .uri = "/switch/top/on",     .method = HTTP_POST, .handler = handler_switch_top_on,           .user_ctx = NULL },
    { .uri = "/switch/top/off",    .method = HTTP_POST, .handler = handler_switch_top_off,          .user_ctx = NULL },
    { .uri = "/switch/bottom/on",  .method = HTTP_POST, .handler = handler_switch_bottom_on,        .user_ctx = NULL },
    { .uri = "/switch/bottom/off", .method = HTTP_POST, .handler = handler_switch_bottom_off,       .user_ctx = NULL },
    { .uri = "/switch/shower/on",  .method = HTTP_POST, .handler = handler_switch_shower_on,        .user_ctx = NULL },
    { .uri = "/switch/shower/off", .method = HTTP_POST, .handler = handler_switch_shower_off,       .user_ctx = NULL },
    { .uri = "/switch/bath/on",    .method = HTTP_POST, .handler = handler_switch_bath_on,          .user_ctx = NULL },
    { .uri = "/switch/bath/off",   .method = HTTP_POST, .handler = handler_switch_bath_off,         .user_ctx = NULL },
    { .uri = "/switch/pair",       .method = HTTP_POST, .handler = handler_switch_pair,             .user_ctx = NULL },
    { .uri = "/switch/pair",       .method = HTTP_GET,  .handler = handler_get_pair_state,          .user_ctx = NULL },
    { .uri = "/switch/clear",      .method = HTTP_POST, .handler = handler_switch_clear,            .user_ctx = NULL },
    { .uri = "/switch/*",          .method = HTTP_POST, .handler = handler_switch_post_wildcard,    .user_ctx = NULL },

    // V1 ESPHome compatibility (wildcard)
    { .uri = "/sensor/*",          .method = HTTP_GET,  .handler = handler_sensor_v1,               .user_ctx = NULL },

    { .uri = "/api/v1/raw/info", .method = HTTP_GET, .handler = handler_raw_archive_info, .user_ctx = NULL },
    { .uri = "/api/v1/raw/page", .method = HTTP_GET, .handler = handler_raw_archive_page, .user_ctx = NULL },
    { .uri = "/api/v1/archive/info", .method = HTTP_GET, .handler = handler_archive_info, .user_ctx = NULL },
    { .uri = "/api/v1/archive/page", .method = HTTP_GET, .handler = handler_archive_page, .user_ctx = NULL },
    { .uri = "/api/v1/zigbee/roles", .method = HTTP_GET, .handler = handler_zigbee_roles, .user_ctx = NULL },
    { .uri = "/api/v1/zigbee/roles", .method = HTTP_POST, .handler = handler_zigbee_roles, .user_ctx = NULL },
    { .uri = "/api/v1/zigbee/join", .method = HTTP_GET, .handler = handler_zigbee_join_status, .user_ctx = NULL },
    { .uri = "/api/v1/commissioning/status", .method = HTTP_GET, .handler = handler_commissioning_status, .user_ctx = NULL },
    { .uri = "/api/v1/commissioning/request", .method = HTTP_POST, .handler = handler_commissioning_request, .user_ctx = NULL },
    { .uri = "/api/v1/commissioning/close", .method = HTTP_POST, .handler = handler_commissioning_close, .user_ctx = NULL },
    { .uri = "/api/v1/sensors/assign", .method = HTTP_POST, .handler = handler_sensor_assign, .user_ctx = NULL },
    { .uri = "/api/v1/sensors/rescan", .method = HTTP_POST, .handler = handler_commissioning_rescan, .user_ctx = NULL },
    { .uri = "/api/v1/sensors", .method = HTTP_GET, .handler = handler_get_research_sensors, .user_ctx = NULL },

    // V2 GET routes
    { .uri = "/sensors",           .method = HTTP_GET,  .handler = handler_get_sensors,             .user_ctx = NULL },
    { .uri = "/sensors/map",       .method = HTTP_GET,  .handler = handler_get_sensor_map,          .user_ctx = NULL },
    { .uri = "/state",             .method = HTTP_GET,  .handler = handler_get_state,               .user_ctx = NULL },
    { .uri = "/profiles",          .method = HTTP_GET,  .handler = handler_get_profiles,            .user_ctx = NULL },
    { .uri = "/presets/*",         .method = HTTP_GET,  .handler = handler_get_presets,             .user_ctx = NULL },
    { .uri = "/wizard",            .method = HTTP_GET,  .handler = handler_get_wizard,              .user_ctx = NULL },
    { .uri = "/energy",            .method = HTTP_GET,  .handler = handler_get_energy,              .user_ctx = NULL },

    // V2 POST routes
    { .uri = "/profiles/*",        .method = HTTP_POST, .handler = handler_post_profile,            .user_ctx = NULL },
    { .uri = "/active_profile",    .method = HTTP_POST, .handler = handler_post_active_profile,     .user_ctx = NULL },
    { .uri = "/presets/*",         .method = HTTP_POST, .handler = handler_post_preset,             .user_ctx = NULL },
    { .uri = "/wizard/step",       .method = HTTP_POST, .handler = handler_post_wizard_step,        .user_ctx = NULL },
    { .uri = "/wizard/complete",   .method = HTTP_POST, .handler = handler_post_wizard_complete,    .user_ctx = NULL },
    { .uri = "/calibrate/cold",    .method = HTTP_POST, .handler = handler_post_cal_cold,           .user_ctx = NULL },
    { .uri = "/calibrate/hot",     .method = HTTP_POST, .handler = handler_post_cal_hot,            .user_ctx = NULL },
    { .uri = "/calibrate/post_draw",.method = HTTP_POST,.handler = handler_post_cal_post_draw,      .user_ctx = NULL },
    { .uri = "/energy",            .method = HTTP_POST, .handler = handler_post_energy,             .user_ctx = NULL },
    { .uri = "/sensors/rescan",    .method = HTTP_POST, .handler = handler_post_sensor_rescan,       .user_ctx = NULL },
    { .uri = "/sensors/swap",      .method = HTTP_POST, .handler = handler_post_sensor_swap,         .user_ctx = NULL },
    { .uri = "/sensors/gpio",      .method = HTTP_POST, .handler = handler_post_sensor_gpio,         .user_ctx = NULL },
};

#define ROUTE_COUNT (sizeof(s_routes) / sizeof(s_routes[0]))

// ── Server Start ───────────────────────────────────────────────
esp_err_t http_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port      = 80;
    config.max_open_sockets = 7;
    config.lru_purge_enable = true; // idle browser connections must not exhaust all sockets
    config.max_uri_handlers = ROUTE_COUNT + 4;
    config.uri_match_fn     = httpd_uri_match_wildcard;
    config.stack_size       = 8192;

    httpd_handle_t server = NULL;
    ESP_LOGI(TAG, "HTTP start: internal free=%u largest=%u stack=%u", unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)), unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)), unsigned(config.stack_size));
    const esp_err_t start_error=httpd_start(&server, &config);
    if(start_error!=ESP_OK){ESP_LOGE(TAG,"HTTP start failed: %s; no reboot",esp_err_to_name(start_error));return start_error;}

    for (size_t i = 0; i < ROUTE_COUNT; i++) {
        esp_err_t err = httpd_register_uri_handler(server, &s_routes[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register route %s: %s",
                     s_routes[i].uri, esp_err_to_name(err));
            httpd_stop(server);
            return err;
        }
    }

    ESP_LOGI(TAG, "HTTP server started on port 80 (%zu routes)", ROUTE_COUNT);
    return ESP_OK;
}
