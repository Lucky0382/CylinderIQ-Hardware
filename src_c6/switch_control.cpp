// CylinderIQ Hub V2 — switch_control.cpp (ESP32-C6)
// Handles Zigbee switch control requests received from S3 over UART.

#include "switch_control.h"
#include "zigbee_coord.h"
#include "research/tapiq_runtime.hpp"
#include "research/clock_relay.hpp"
#include "research/ota_receiver.hpp"
#include "research/tapota_relay.hpp"
#include "../src/research/diagnostics.hpp"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "cJSON.h"
#include "esp_log.h"
#include <cmath>
#include <cstdint>

static const char *TAG = "switch_ctrl";

static cJSON *switch_to_json(switch_id_t sw)
{
    zb_switch_t st = zigbee_coord_switch_get(sw);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "paired", st.paired);
    if(st.state_known)cJSON_AddStringToObject(obj,"state",st.on?"on":"off");
    else cJSON_AddNullToObject(obj,"state");
    cJSON_AddBoolToObject(obj,"state_known",st.state_known);
    cJSON_AddNullToObject(obj,"voltage_v");
    cJSON_AddNullToObject(obj,"current_a");
    cJSON_AddNullToObject(obj,"power_w");
    cJSON_AddNullToObject(obj,"energy_kwh");
    if (st.paired) {
        char addr_str[8];
        snprintf(addr_str, sizeof(addr_str), "0x%04X", st.short_addr);
        if(st.short_addr<0xfff8)cJSON_AddStringToObject(obj,"addr",addr_str);
        else cJSON_AddNullToObject(obj,"addr");
        char ieee[17];for(unsigned i=0;i<8;++i)snprintf(ieee+i*2,3,"%02X",unsigned(st.ieee[7-i]));
        cJSON_AddStringToObject(obj,"ieee",ieee);
    }
    return obj;
}

static const char *slot_to_str(switch_id_t sw)
{
    switch (sw) {
        case SWITCH_TOP:    return "top";
        case SWITCH_BOTTOM: return "bottom";
        case SWITCH_SHOWER: return "shower";
        case SWITCH_BATH:   return "bath";
        default:            return "unknown";
    }
}

static bool parse_slot(const char *json_str, switch_id_t *out)
{
    if (!json_str || !json_str[0]) return false;
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;
    cJSON *jslot = cJSON_GetObjectItem(root, "slot");
    bool ok = false;
    if (jslot && cJSON_IsString(jslot)) {
        if (strcmp(jslot->valuestring, "top") == 0) {
            *out = SWITCH_TOP; ok = true;
        } else if (strcmp(jslot->valuestring, "bottom") == 0) {
            *out = SWITCH_BOTTOM; ok = true;
        } else if (strcmp(jslot->valuestring, "shower") == 0) {
            *out = SWITCH_SHOWER; ok = true;
        } else if (strcmp(jslot->valuestring, "bath") == 0) {
            *out = SWITCH_BATH; ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}


// Canonical IEEE display order is most-significant byte first.
// Only explicit JSON null clears an assignment.
static int role_hex(char c) {
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    if(c>='A'&&c<='F')return c-'A'+10;
    return -1;
}
static bool role_ieee(cJSON* item,uint8_t (&out)[8]) {
    if(cJSON_IsNull(item)){memset(out,0,8);return true;}
    if(!cJSON_IsString(item)||!item->valuestring||strlen(item->valuestring)!=16)return false;
    bool nonzero=false,nonff=false;
    for(unsigned i=0;i<8;++i){
        const int a=role_hex(item->valuestring[2*i]),b=role_hex(item->valuestring[2*i+1]);
        if(a<0||b<0)return false;
        out[7-i]=static_cast<uint8_t>((a<<4)|b);
        nonzero|=out[7-i]!=0;nonff|=out[7-i]!=255;
    }
    return nonzero&&nonff;
}
static cJSON* role_json(const uint8_t* id) {
    bool empty=true;for(unsigned i=0;i<8;++i)empty&=id[i]==0;
    if(empty)return cJSON_CreateNull();
    char text[17];for(unsigned i=0;i<8;++i)snprintf(text+2*i,3,"%02X",unsigned(id[7-i]));
    return cJSON_CreateString(text);
}
static char* roles_response() {
    const auto roles=zigbee_coord_roles_get();
    auto* root=cJSON_CreateObject();if(!root)return nullptr;
    bool ok=cJSON_AddNumberToObject(root,"v",1)&&
        cJSON_AddNumberToObject(root,"revision",roles.revision)&&
        cJSON_AddBoolToObject(root,"storage_ok",roles.storage_ok);
    if(ok) {
        auto* u=role_json(roles.upper);auto* l=role_json(roles.lower);
        if(u&&l){cJSON_AddItemToObject(root,"upper",u);cJSON_AddItemToObject(root,"lower",l);}
        else {cJSON_Delete(u);cJSON_Delete(l);ok=false;}
    }
    char* out=ok?cJSON_PrintUnformatted(root):nullptr;cJSON_Delete(root);return out;
}

static bool add_u64_string(cJSON* root,const char* name,uint64_t value){
    char text[24];snprintf(text,sizeof(text),"%llu",static_cast<unsigned long long>(value));
    return cJSON_AddStringToObject(root,name,text)!=nullptr;
}
static char* tapiq_snapshot_json(unsigned index,const ciq::TapDeviceSnapshot& s,unsigned total){
    auto* root=cJSON_CreateObject();if(!root)return nullptr;
    char ieee[17];for(unsigned i=0;i<8;++i)snprintf(ieee+2*i,3,"%02X",unsigned(s.ieee[7-i]));
    const auto& v=s.data;
    bool ok=cJSON_AddNumberToObject(root,"v",1)&&cJSON_AddNumberToObject(root,"index",index)&&
        cJSON_AddNumberToObject(root,"total",total)&&cJSON_AddStringToObject(root,"ieee",ieee)&&
        cJSON_AddBoolToObject(root,"address_known",s.address_known)&&
        cJSON_AddBoolToObject(root,"model_verified",s.model_verified)&&
        cJSON_AddStringToObject(root,"clock","c6_monotonic_ms")&&add_u64_string(root,"now_ms",s.now_ms)&&
        cJSON_AddBoolToObject(root,"snapshot_only",true)&&cJSON_AddBoolToObject(root,"durable",false)&&
        add_u64_string(root,"gaps",v.gaps)&&add_u64_string(root,"abandoned",v.abandoned)&&
        add_u64_string(root,"boot_changes",v.boot_changes)&&add_u64_string(root,"duplicates",v.duplicates)&&
        add_u64_string(root,"conflicts",v.conflicts);
    if(ok&&v.sample_known){
        const auto& b=v.sample;auto* o=cJSON_AddObjectToObject(root,"sample");
        ok=o&&add_u64_string(o,"boot",b.boot)&&add_u64_string(o,"seq",b.seq)&&
            add_u64_string(o,"attempt_ms",b.attempt_ms)&&add_u64_string(o,"received_c6_ms",v.sample_rx_ms)&&
            cJSON_AddBoolToObject(o,"scan_ok",b.scan_ok)&&
            (b.conversion_delta==tapiq::no_conversion?cJSON_AddNullToObject(o,"conversion_ms")!=nullptr:
             add_u64_string(o,"conversion_ms",b.attempt_ms+b.conversion_delta));
        auto* a=ok?cJSON_AddArrayToObject(o,"readings"):nullptr;ok=a!=nullptr;
        for(uint8_t i=0;ok&&i<b.count;++i){
            const auto& r=b.readings[i];auto* item=cJSON_CreateObject();
            if(!item){ok=false;break;}cJSON_AddItemToArray(a,item);
            char rom[17];for(unsigned j=0;j<8;++j)snprintf(rom+2*j,3,"%02X",unsigned(r.rom[j]));
            ok=cJSON_AddStringToObject(item,"rom",rom)&&cJSON_AddNumberToObject(item,"quality",r.quality)&&
                add_u64_string(item,"read_ms",b.attempt_ms+r.read_delta)&&
                (r.quality==0?cJSON_AddNumberToObject(item,"raw16",r.raw16):cJSON_AddNullToObject(item,"raw16"))&&
                (r.quality==0?cJSON_AddNumberToObject(item,"celsius",double(r.raw16)/16):cJSON_AddNullToObject(item,"celsius"));
        }
    }else if(ok)ok=cJSON_AddNullToObject(root,"sample")!=nullptr;
    if(ok&&v.ambient_known){
        const auto& a=v.ambient;auto* o=cJSON_AddObjectToObject(root,"ambient");
        ok=o&&add_u64_string(o,"boot",a.boot)&&add_u64_string(o,"sample_ms",a.ms)&&
            add_u64_string(o,"received_c6_ms",v.ambient_rx_ms)&&cJSON_AddNumberToObject(o,"quality",a.quality)&&
            (a.quality==0?cJSON_AddNumberToObject(o,"temperature_c",double(a.temp_tenths)/10):cJSON_AddNullToObject(o,"temperature_c"))&&
            (a.quality==0?cJSON_AddNumberToObject(o,"rh_pct",double(a.rh_tenths)/10):cJSON_AddNullToObject(o,"rh_pct"));
    }else if(ok)ok=cJSON_AddNullToObject(root,"ambient")!=nullptr;
    if(ok&&v.event_known){
        const auto& e=v.event;auto* o=cJSON_AddObjectToObject(root,"event");
        ok=o&&add_u64_string(o,"boot",e.key.boot)&&add_u64_string(o,"id",e.key.id)&&
            add_u64_string(o,"revision",e.key.revision)&&cJSON_AddNumberToObject(o,"kind",e.kind)&&
            add_u64_string(o,"edge_ms",e.edge_ms)&&add_u64_string(o,"received_c6_ms",v.event_rx_ms)&&
            cJSON_AddBoolToObject(o,"acknowledged",false);
    }else if(ok)ok=cJSON_AddNullToObject(root,"event")!=nullptr;
    char* out=ok?cJSON_PrintUnformatted(root):nullptr;cJSON_Delete(root);return out;
}
void switch_control_dispatch(const char *method,
                             const char *path,
                             const char *body,
                             int        *out_status,
                             char      **out_body)
{
    *out_status = 200;
    *out_body = NULL;

    if(!strcmp(method,"GET")&&!strcmp(path,"/research/clock")){
        const auto rx=uint64_t(esp_timer_get_time()/1000);
        if(ciqdiag::history_error!=ESP_OK){*out_status=503;return;}
        ciq::TapDeviceSnapshot snapshot{};unsigned total=0;
        ciq::tap_device_snapshot(0,snapshot,total);
        const auto tx=uint64_t(esp_timer_get_time()/1000);
        auto* o=cJSON_CreateObject();
        if(o){
            ciqdiag::add_u64(o,"boot",ciqdiag::history.total);ciqdiag::add_u64(o,"rx_ms",rx);ciqdiag::add_u64(o,"tx_ms",tx);
            cJSON_AddNumberToObject(o,"inventory_count",total);
            *out_body=cJSON_PrintUnformatted(o);cJSON_Delete(o);
        }
        *out_status=*out_body?200:503;return;
    }
    if(!strcmp(method,"GET")&&!strncmp(path,"/research/clock/tap/",20)){
        const char* p=path+20;unsigned index=0;
        if(!*p){*out_status=400;return;}
        for(;*p;++p){if(*p<'0'||*p>'9'||index>3){*out_status=400;return;}index=index*10+unsigned(*p-'0');}
        if(index>=32){*out_status=400;return;}
        ciq::TapDeviceSnapshot snapshot{};unsigned total=0;
        if(!ciq::tap_device_snapshot(index,snapshot,total)||!snapshot.model_verified||!snapshot.address_known){*out_status=404;return;}
        ciq::Ieee ieee{};iqclock::Response response;
        if(!ciq::tap_clock_exchange(index,ieee,response)){*out_status=503;return;}
        auto* o=cJSON_CreateObject();
        if(o){
            // SDK byte order, same identity as persistent event frame.
            char hex[17];ciqdiag::hex(ieee.data(),ieee.size(),hex);cJSON_AddStringToObject(o,"ieee_wire",hex);
            ciqdiag::add_u64(o,"boot",response.boot);ciqdiag::add_u64(o,"rx_ms",response.rx_ms);ciqdiag::add_u64(o,"tx_ms",response.tx_ms);
            *out_body=cJSON_PrintUnformatted(o);cJSON_Delete(o);
        }
        *out_status=*out_body?200:503;return;
    }
    if(ciq::tapota_uart_dispatch(method,path,body,out_status,out_body))return;
    if(ciq::ota_uart_dispatch(method,path,body,out_status,out_body))return;

    if(!strcmp(method,"GET")&&!strcmp(path,"/research/diagnostics")){
        auto* obj=ciqdiag::snapshot("ciq-c6",true);
        if(!obj){*out_status=503;return;}
        bool online=false;uint16_t pan=0;uint8_t channel=0;
        zigbee_coord_get_network_info(&pan,&channel,&online);
        unsigned total=0;zb_discovered_t first{};
        zigbee_coord_inventory(0,&first,1,&total);
        cJSON_AddBoolToObject(obj,"zigbee_online",online);
        if(online){cJSON_AddNumberToObject(obj,"zigbee_pan",pan);cJSON_AddNumberToObject(obj,"zigbee_channel",channel);}
        else{cJSON_AddNullToObject(obj,"zigbee_pan");cJSON_AddNullToObject(obj,"zigbee_channel");}
        cJSON_AddNumberToObject(obj,"inventory_count",total);
        cJSON_AddNumberToObject(obj,"tap_raw_queue_drops",ciq::tap_raw_queue_drops());
        cJSON_AddNumberToObject(obj,"meter_archive_queue_drops",zigbee_coord_meter_archive_drops());
        const auto roles=zigbee_coord_roles_get();
        cJSON_AddBoolToObject(obj,"roles_storage_ok",roles.storage_ok);
        cJSON_AddNumberToObject(obj,"roles_revision",roles.revision);
        *out_body=cJSON_PrintUnformatted(obj);cJSON_Delete(obj);
        *out_status=*out_body?200:503;return;
    }
    // Research mapping is independent of legacy slot control.
    if(strcmp(path,"/research/roles")==0) {
        if(strcmp(method,"GET")==0) {
            *out_body=roles_response();*out_status=*out_body?200:503;return;
        }
        if(strcmp(method,"POST")==0) {
            auto* root=cJSON_ParseWithOpts(body,nullptr,1);
            uint8_t upper[8]{},lower[8]{};unsigned seen=0;
            if(cJSON_IsObject(root))for(auto* j=root->child;j;j=j->next) {
                const unsigned bit=!j->string?0:strcmp(j->string,"expected_revision")==0?1:
                    strcmp(j->string,"upper")==0?2:strcmp(j->string,"lower")==0?4:0;
                if(!bit||(seen&bit)){seen=0;break;}seen|=bit;
            }
            auto* revision=cJSON_GetObjectItemCaseSensitive(root,"expected_revision");
            if(seen!=7||!cJSON_IsNumber(revision)||!std::isfinite(revision->valuedouble)||
               revision->valuedouble<0||revision->valuedouble>UINT32_MAX||
               std::floor(revision->valuedouble)!=revision->valuedouble||
               !role_ieee(cJSON_GetObjectItemCaseSensitive(root,"upper"),upper)||
               !role_ieee(cJSON_GetObjectItemCaseSensitive(root,"lower"),lower)) {
                cJSON_Delete(root);*out_status=400;*out_body=strdup("{\"error\":\"invalid role transaction\"}");return;
            }
            const auto expected=static_cast<uint32_t>(revision->valuedouble);cJSON_Delete(root);
            *out_status=zigbee_coord_roles_set(expected,upper,lower);
            *out_body=roles_response();
            if(!*out_body)*out_status=503;
            return;
        }
    }
    if(strcmp(method,"GET")==0&&strcmp(path,"/research/join")==0) {
        const auto ps=zigbee_coord_pair_state();
        bool online=false;zigbee_coord_get_network_info(nullptr,nullptr,&online);
        char text[128];
        snprintf(text,sizeof(text),"{\"online\":%s,\"open\":%s,\"remaining_s\":%u}",
            online?"true":"false",ps.open?"true":"false",unsigned(ps.remaining_s));
        *out_body=strdup(text);*out_status=*out_body?200:503;return;
    }
    // These exact paths are reached only through the S3's internal wired bridge.
    if(strcmp(method,"POST")==0&&(strcmp(path,"/research/join/open")==0||strcmp(path,"/research/join/close")==0)) {
        if(body&&*body){*out_status=400;*out_body=strdup("{\"error\":\"body not accepted\"}");return;}
        const bool open=strcmp(path,"/research/join/open")==0;
        *out_status=zigbee_coord_join_window(open?180:0);
        *out_body=strdup(*out_status==200?"{\"accepted\":true}":"{\"accepted\":false}");
        return;
    }

    // Discovery inventory is paginated to stay below the UART frame limit.
    if(strcmp(method,"GET")==0&&strncmp(path,"/devices/",9)==0) {
        const char* p=path+9;unsigned offset=0;
        if(!*p){*out_status=400;*out_body=strdup("{\"error\":\"invalid offset\"}");return;}
        for(;*p;++p){
            if(*p<'0'||*p>'9'||offset>32){*out_status=400;*out_body=strdup("{\"error\":\"invalid offset\"}");return;}
            offset=offset*10+unsigned(*p-'0');
        }
        if(offset>32){*out_status=400;*out_body=strdup("{\"error\":\"invalid offset\"}");return;}
        zb_discovered_t devices[4]{};
        unsigned total=0;
        const unsigned n=zigbee_coord_inventory(offset,devices,4,&total);
        cJSON* root=cJSON_CreateObject();
        if(!root){*out_status=503;return;}
        cJSON_AddNumberToObject(root,"v",1);
        cJSON_AddNumberToObject(root,"offset",offset);
        cJSON_AddNumberToObject(root,"total",total);
        cJSON_AddNumberToObject(root,"count",n);
        if(offset+n<total)cJSON_AddNumberToObject(root,"next_offset",offset+n);
        else cJSON_AddNullToObject(root,"next_offset");
        cJSON* array=cJSON_AddArrayToObject(root,"devices");
        if(!array){cJSON_Delete(root);*out_status=503;return;}
        for(unsigned i=0;i<n;++i){
            const auto& d=devices[i];char ieee[17],ms[24];
            for(unsigned j=0;j<8;++j)snprintf(ieee+j*2,3,"%02X",unsigned(d.ieee[7-j]));
            snprintf(ms,sizeof(ms),"%llu",static_cast<unsigned long long>(d.announced_ms));
            cJSON* item=cJSON_CreateObject();
            if(!item){cJSON_Delete(root);*out_status=503;return;}
            cJSON_AddItemToArray(array,item);
            if(!cJSON_AddStringToObject(item,"ieee",ieee)||
               !cJSON_AddStringToObject(item,"announced_mono_ms",ms)||
               !cJSON_AddBoolToObject(item,"address_known",d.address_known)||
               !(d.address_known?cJSON_AddNumberToObject(item,"short_addr",d.short_addr):cJSON_AddNullToObject(item,"short_addr"))){
                cJSON_Delete(root);*out_status=503;return;
            }
        }
        *out_body=cJSON_PrintUnformatted(root);cJSON_Delete(root);
        *out_status=*out_body?200:503;return;
    }

    // Bench snapshot: one inventory index; no archival or control authority.
    if(strcmp(method,"GET")==0&&strncmp(path,"/tapiq/",7)==0){
        const char* p=path+7;unsigned index=0;
        if(!*p){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
        for(;*p;++p){
            if(*p<'0'||*p>'9'||index>31){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
            index=index*10+unsigned(*p-'0');
        }
        if(index>31){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
        ciq::TapDeviceSnapshot s;unsigned total=0;
        if(!ciq::tap_device_snapshot(index,s,total)){
            *out_status=404;*out_body=strdup("{\"error\":\"device not discovered\"}");return;
        }
        *out_body=tapiq_snapshot_json(index,s,total);*out_status=*out_body?200:503;return;
    }

    // One IEEE device per page, keeping escaped UART response bounded.
    if(strcmp(method,"GET")==0&&strncmp(path,"/metering/",10)==0) {
        const char* p=path+10;unsigned index=0;
        if(!*p){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
        for(;*p;++p) {
            if(*p<'0'||*p>'9'||index>31){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
            index=index*10+unsigned(*p-'0');
        }
        if(index>31){*out_status=400;*out_body=strdup("{\"error\":\"invalid index\"}");return;}
        zb_metering_t meter{};unsigned total=0;
        if(!zigbee_coord_metering(index,&meter,&total)) {
            *out_status=404;*out_body=strdup("{\"error\":\"device not discovered\"}");return;
        }
        cJSON* root=cJSON_CreateObject();
        if(!root){*out_status=503;return;}
        char ieee[17],stamp[24];
        for(unsigned i=0;i<8;++i)snprintf(ieee+i*2,3,"%02X",unsigned(meter.ieee[7-i]));
        snprintf(stamp,sizeof(stamp),"%llu",static_cast<unsigned long long>(meter.now_ms));
        bool ok=cJSON_AddNumberToObject(root,"v",1)&&
            cJSON_AddNumberToObject(root,"index",index)&&cJSON_AddNumberToObject(root,"total",total)&&
            cJSON_AddStringToObject(root,"ieee",ieee)&&cJSON_AddBoolToObject(root,"address_known",meter.address_known)&&
            cJSON_AddBoolToObject(root,"model_verified",meter.model_verified)&&
            cJSON_AddStringToObject(root,"manufacturer",meter.manufacturer)&&cJSON_AddStringToObject(root,"model",meter.model)&&
            cJSON_AddStringToObject(root,"clock","c6_monotonic_ms")&&cJSON_AddStringToObject(root,"now_ms",stamp);
        // Coordinator-wide diagnostics (not per-device); counters reset at boot.
        auto* diag=ok?cJSON_AddObjectToObject(root,"identity_diagnostics"):nullptr;
        ok=diag&&cJSON_AddStringToObject(diag,"scope","coordinator_boot");
        const char* identity_names[]={"selected","lock_failed","address_mismatch","submitted","last_tsn","basic_responses","last_response_status","basic_variables","last_attr_status","basic_attributes","last_attr_id","last_attr_type","last_attr_size","last_first_byte","endpoint_rejected","address_rejected","ieee_rejected","inventory_rejected","parser_accepted","parser_rejected","last_src_type","last_src_ep","last_dst_ep","custom_received","custom_src_type","custom_src_ep","custom_dst_ep","custom_header_rejected","custom_address_rejected","custom_accepted","custom_decode_rejected","custom_unaccepted"};
        static_assert(sizeof(identity_names)/sizeof(identity_names[0])==ZB_ID_COUNT,"identity diagnostic schema");
        for(unsigned i=0;ok&&i<ZB_ID_COUNT;++i)
            ok=cJSON_AddNumberToObject(diag,identity_names[i],meter.identity_diag[i])!=nullptr;
        const char* names[]={"relay","voltage_v","current_a","power_w","energy_kwh"};
        for(unsigned i=0;ok&&i<5;++i) {
            const auto& field=meter.fields[i];
            auto* o=cJSON_AddObjectToObject(root,names[i]);if(!o){ok=false;break;}
            char raw[24];snprintf(raw,sizeof(raw),"%lld",static_cast<long long>(field.raw));
            snprintf(stamp,sizeof(stamp),"%llu",static_cast<unsigned long long>(field.sample_ms));
            ok=cJSON_AddBoolToObject(o,"raw_known",field.known)&&
               (field.known?cJSON_AddStringToObject(o,"raw",raw):cJSON_AddNullToObject(o,"raw"))&&
               (field.known?cJSON_AddStringToObject(o,"sample_ms",stamp):cJSON_AddNullToObject(o,"sample_ms"))&&
               cJSON_AddNumberToObject(o,"multiplier",field.multiplier)&&cJSON_AddNumberToObject(o,"divisor",field.divisor);
            if(ok)ok=std::isfinite(field.value)?
                cJSON_AddNumberToObject(o,"value",field.value)!=nullptr:cJSON_AddNullToObject(o,"value")!=nullptr;
        }
        if(ok)*out_body=cJSON_PrintUnformatted(root);
        cJSON_Delete(root);*out_status=*out_body?200:503;return;
    }

    // GET /switches
    if (strcmp(path, "/switches") == 0 && strcmp(method, "GET") == 0) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddItemToObject(root, "top",    switch_to_json(SWITCH_TOP));
        cJSON_AddItemToObject(root, "bottom", switch_to_json(SWITCH_BOTTOM));
        cJSON_AddItemToObject(root, "shower", switch_to_json(SWITCH_SHOWER));
        cJSON_AddItemToObject(root, "bath",   switch_to_json(SWITCH_BATH));

        uint16_t pan_id = 0;
        uint8_t channel = 0;
        bool online = false;
        zigbee_coord_get_network_info(&pan_id, &channel, &online);

        cJSON_AddBoolToObject(root, "coordinator_online", online);
        char pan_str[16];
        snprintf(pan_str, sizeof(pan_str), "0x%04X", pan_id);
        cJSON_AddStringToObject(root, "pan_id", pan_str);
        cJSON_AddNumberToObject(root, "channel", channel);

        zb_pair_state_t ps = zigbee_coord_pair_state();
        cJSON_AddBoolToObject(root, "permit_join_open", ps.open);
        cJSON_AddNumberToObject(root, "remaining_s", ps.remaining_s);

        *out_body = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        *out_status = 200;
        return;
    }

    // C6 discovery-only stage: block obsolete mutation routes until the
    // explicit research commissioning/control protocol is integrated.
    if(strcmp(method,"POST")==0) {
        *out_status=503;
        *out_body=strdup("{\"error\":\"research discovery only\"}");
        return;
    }

    // POST /switch/top/on
    if (strcmp(path, "/switch/top/on") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_TOP, true);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"top not paired\"}");
        return;
    }

    // POST /switch/top/off
    if (strcmp(path, "/switch/top/off") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_TOP, false);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"top not paired\"}");
        return;
    }

    // POST /switch/bottom/on
    if (strcmp(path, "/switch/bottom/on") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_BOTTOM, true);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"bottom not paired\"}");
        return;
    }

    // POST /switch/bottom/off
    if (strcmp(path, "/switch/bottom/off") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_BOTTOM, false);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"bottom not paired\"}");
        return;
    }

    // POST /switch/shower/on
    if (strcmp(path, "/switch/shower/on") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_SHOWER, true);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"shower valve not paired\"}");
        return;
    }

    // POST /switch/shower/off
    if (strcmp(path, "/switch/shower/off") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_SHOWER, false);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"shower valve not paired\"}");
        return;
    }

    // POST /switch/bath/on
    if (strcmp(path, "/switch/bath/on") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_BATH, true);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"bath valve not paired\"}");
        return;
    }

    // POST /switch/bath/off
    if (strcmp(path, "/switch/bath/off") == 0 && strcmp(method, "POST") == 0) {
        bool ok = zigbee_coord_switch_set(SWITCH_BATH, false);
        *out_status = ok ? 200 : 409;
        *out_body = strdup(ok ? "{\"ok\":true}" : "{\"error\":\"bath valve not paired\"}");
        return;
    }

    // POST /switch/pair
    if (strcmp(path, "/switch/pair") == 0 && strcmp(method, "POST") == 0) {
        switch_id_t slot;
        if (!parse_slot(body, &slot)) {
            *out_status = 400;
            *out_body = strdup("{\"error\":\"slot must be top, bottom, shower, or bath\"}");
            return;
        }
        int duration_s = 180;
        if (body && body[0]) {
            cJSON *root = cJSON_Parse(body);
            if (root) {
                cJSON *jdur = cJSON_GetObjectItem(root, "duration");
                if (jdur && cJSON_IsNumber(jdur) && jdur->valueint > 0 && jdur->valueint <= 255) {
                    duration_s = jdur->valueint;
                }
                cJSON_Delete(root);
            }
        }
        zigbee_coord_permit_join(slot, (uint8_t)duration_s);
        char resp[96];
        snprintf(resp, sizeof(resp),
                 "{\"ok\":true,\"slot\":\"%s\",\"duration_s\":%d}",
                 slot_to_str(slot), duration_s);
        *out_status = 200;
        *out_body = strdup(resp);
        return;
    }

    // GET /switch/pair
    if (strcmp(path, "/switch/pair") == 0 && strcmp(method, "GET") == 0) {
        zb_pair_state_t ps = zigbee_coord_pair_state();
        char resp[128];
        if (ps.open) {
            snprintf(resp, sizeof(resp),
                     "{\"open\":true,\"slot\":\"%s\",\"remaining_s\":%d}",
                     slot_to_str(ps.target),
                     ps.remaining_s);
        } else {
            snprintf(resp, sizeof(resp), "{\"open\":false,\"remaining_s\":0}");
        }
        *out_status = 200;
        *out_body = strdup(resp);
        return;
    }

    // POST /switch/clear
    if (strcmp(path, "/switch/clear") == 0 && strcmp(method, "POST") == 0) {
        switch_id_t slot;
        if (!parse_slot(body, &slot)) {
            *out_status = 400;
            *out_body = strdup("{\"error\":\"slot must be top, bottom, shower, or bath\"}");
            return;
        }
        zigbee_coord_clear(slot);
        *out_status = 200;
        *out_body = strdup("{\"ok\":true}");
        return;
    }

    // POST /switch/reset_network
    if (strcmp(path, "/switch/reset_network") == 0 && strcmp(method, "POST") == 0) {
        zigbee_coord_reset_network();
        *out_status = 200;
        *out_body = strdup("{\"ok\":true,\"message\":\"network reset initiated\"}");
        return;
    }

    ESP_LOGW(TAG, "Unknown route %s %s", method, path);
    *out_status = 404;
    *out_body = strdup("{\"error\":\"not found\"}");
}
