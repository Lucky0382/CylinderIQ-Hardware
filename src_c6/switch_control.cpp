// CylinderIQ Hub V2 — switch_control.cpp (ESP32-C6)
// Handles Zigbee switch control requests received from S3 over UART.

#include "switch_control.h"
#include "zigbee_coord.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "cJSON.h"
#include "esp_log.h"
#include <cmath>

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

void switch_control_dispatch(const char *method,
                             const char *path,
                             const char *body,
                             int        *out_status,
                             char      **out_body)
{
    *out_status = 200;
    *out_body = NULL;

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
