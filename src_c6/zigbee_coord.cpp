// CylinderIQ Hub V2 — zigbee_coord.cpp (ESP32-C6)
//
// Zigbee 3.0 Coordinator. Runs alongside Wi-Fi using the ESP32-C6
// built-in radio coexistence (Wi-Fi + IEEE 802.15.4 share the 2.4GHz
// RF front-end via time-division multiplexing).
//
// Architecture:
//   - zigbee_task() runs esp_zb_main_loop_iteration() continuously
//   - HTTP tasks call zigbee_coord_switch_set() which acquires the
//     Zigbee lock, sends a ZCL On/Off command, then releases the lock
//   - Paired switch IEEE addresses are stored in NVS namespace "zb"
//   - On reboot, NVS is read and runtime state is restored
//
// MOES 20A switch Zigbee profile:
//   Profile:  HA (0x0104)
//   Device:   On/Off Switch (0x0002) or Mains Power Outlet (0x0009)
//   Endpoint: 1
//   Cluster:  On/Off (0x0006)
//   Commands: 0x00 = Off, 0x01 = On

#include "zigbee_coord.h"
#include "research/device_inventory.hpp"
#include "research/device_roles.hpp"
#include "research/metering.hpp"
#include "research/meter_archive_wire.hpp"
#include "research/report_plan.hpp"
#include "research/tapiq_runtime.hpp"
#include "research/clock_relay.hpp"
#include "research/tap_raw_wire.hpp"
#include <atomic>
#include "esp_random.h"
#include "../src/research/tap_event_ledger.hpp"
#include "uart_proxy.h"
#include <cstdio>
#include "research/tapota_relay.hpp"
#include "esp_zigbee_attribute.h"
#include "esp_zigbee_cluster.h"
#include "esp_zigbee_endpoint.h"
#include "zcl/esp_zigbee_zcl_command.h"
#include "ezbee/core_types.h"
#include "esp_timer.h"

#include <string.h>
#include "esp_log.h"
#include "esp_zigbee_core.h"
#include "esp_zigbee_secur.h"
#include "ha/esp_zigbee_ha_standard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "../src/research/diagnostics.hpp"

// Set storage partition name for esp-zigbee dataset persistence
extern "C" void esp_zigbee_set_storage_name(const char *name);
extern "C" void ezb_secur_tcpol_set_allow_rejoins_with_well_known_key(bool allow);
extern "C" void ezb_plat_crypto_init(void);

static const char *TAG = "zb_coord";

// ── NVS keys ──────────────────────────────────────────────────
#define NVS_NAMESPACE   "zb"
static const char *NVS_IEEE_KEY[SWITCH_COUNT]   = {"top_ieee",  "bot_ieee",  "shw_ieee",  "bth_ieee"};
static const char *NVS_SHORT_KEY[SWITCH_COUNT]  = {"top_short", "bot_short", "shw_short", "bth_short"};
static const char *NVS_EP_KEY[SWITCH_COUNT]     = {"top_ep",    "bot_ep",    "shw_ep",    "bth_ep"};
static const char *NVS_PAIRED_KEY[SWITCH_COUNT] = {"top_ok",    "bot_ok",    "shw_ok",    "bth_ok"};

static const char *slot_name(switch_id_t sw)
{
    switch (sw) {
        case SWITCH_TOP:    return "TOP";
        case SWITCH_BOTTOM: return "BOTTOM";
        case SWITCH_SHOWER: return "SHOWER";
        case SWITCH_BATH:   return "BATH";
        default:            return "UNKNOWN";
    }
}

// ── Runtime state (mutex-protected) ───────────────────────────
static SemaphoreHandle_t s_state_mutex;
static zb_switch_t       s_sw[SWITCH_COUNT];
static ciq::DeviceInventory s_inventory;
static ciq::ImmersionRoles s_roles;
static bool s_roles_storage_ok=false;
static ciq::MeterState s_meters[32];
static ciq::TapReceiver s_tapiq[32];
struct TapOtaReply {ciq::Ieee ieee;tapota::Message message;};
static QueueHandle_t s_tapota_replies=nullptr;
struct ClockReply {ciq::Ieee ieee; iqclock::Response response;};
static QueueHandle_t s_clock_replies=nullptr;
static QueueHandle_t s_tap_events=nullptr;
static QueueHandle_t s_tap_raw=nullptr;
static QueueHandle_t s_meter_archive=nullptr;
static uint64_t s_meter_seq=0;
static std::atomic<uint32_t> s_meter_drops{0};
static uint64_t s_raw_seq=0; // Zigbee callback is the sole producer
static std::atomic<uint32_t> s_raw_drops{0};
static ciq::SetupProgress s_setup[32];
static constexpr ciq::ReportingPlan s_reporting{};
static uint64_t s_last_identity[32]{};
// Coordinator-wide, boot-local identity diagnostics; independent atomic counters.
static std::atomic<uint32_t> s_identity_diag[ZB_ID_COUNT]{};
static uint8_t s_poll_phase[32]{};
static zb_pair_state_t   s_pair = {false, SWITCH_TOP, 0};
static TimerHandle_t     s_pair_timer = NULL;
static bool              s_coord_ready = false;
static uint16_t          s_pan_id = 0xA276;
static uint8_t           s_channel = 11;

// Coordinator endpoint number
#define COORD_ENDPOINT  1

// ── NVS helpers ───────────────────────────────────────────────

static void nvs_save_switch(switch_id_t sw)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_IEEE_KEY[sw],   s_sw[sw].ieee,       8);
    nvs_set_u16 (h, NVS_SHORT_KEY[sw],  s_sw[sw].short_addr);
    nvs_set_u8  (h, NVS_EP_KEY[sw],     s_sw[sw].endpoint ? s_sw[sw].endpoint : 1);
    nvs_set_u8  (h, NVS_PAIRED_KEY[sw], s_sw[sw].paired ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

static void nvs_load_switch(switch_id_t sw)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;

    uint8_t paired = 0;
    nvs_get_u8(h, NVS_PAIRED_KEY[sw], &paired);

    if (paired) {
        size_t len = 8;
        nvs_get_blob(h, NVS_IEEE_KEY[sw],  s_sw[sw].ieee, &len);
        nvs_get_u16 (h, NVS_SHORT_KEY[sw], &s_sw[sw].short_addr);
        uint8_t ep = 1;
        nvs_get_u8(h, NVS_EP_KEY[sw], &ep);
        s_sw[sw].endpoint = ep ? ep : 1;
        ciq::Ieee id{};memcpy(id.data(),s_sw[sw].ieee,8);
        s_sw[sw].paired = ciq::valid_ieee(id);
        s_sw[sw].short_addr=0xffff; // resolve again on announce, not from stale NVS
        s_sw[sw].state_known=false;
        ESP_LOGI(TAG, "Device %s loaded from NVS addr=0x%04X ep=%d",
                 slot_name(sw), s_sw[sw].short_addr, s_sw[sw].endpoint);
    }
    nvs_close(h);
}

static void nvs_clear_switch(switch_id_t sw)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, NVS_IEEE_KEY[sw]);
    nvs_erase_key(h, NVS_SHORT_KEY[sw]);
    nvs_erase_key(h, NVS_EP_KEY[sw]);
    nvs_erase_key(h, NVS_PAIRED_KEY[sw]);
    nvs_commit(h);
    nvs_close(h);
}

// Research assignments are stored in a single versioned NVS blob.
// Legacy mappings and Zigbee network datasets are never erased or migrated implicitly.
static constexpr const char* roles_ns="ciq_research",*roles_key="zb_roles_v1";
static void load_research_roles() {
    nvs_handle_t h;
    auto e=nvs_open(roles_ns,NVS_READONLY,&h);
    if(e==ESP_ERR_NVS_NOT_FOUND){s_roles_storage_ok=true;return;}
    if(e!=ESP_OK)return;
    ciq::RoleBytes b{};size_t n=b.size();
    e=nvs_get_blob(h,roles_key,b.data(),&n);nvs_close(h);
    if(e==ESP_ERR_NVS_NOT_FOUND){s_roles_storage_ok=true;return;}
    s_roles_storage_ok=e==ESP_OK&&ciq::decode_roles(b.data(),n,s_roles);
}
static bool verified_moes_locked(const ciq::Ieee& id) {
    for(size_t i=0;i<s_inventory.count();++i) {
        const auto& d=*s_inventory.at(i);
        if(d.ieee==id&&d.address_known&&s_meters[i].moes())return true;
    }
    return false;
}
zb_roles_t zigbee_coord_roles_get(void) {
    zb_roles_t r{};if(!s_state_mutex)return r;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    r.revision=s_roles.revision;r.storage_ok=s_roles_storage_ok;
    memcpy(r.upper,s_roles.upper.data(),8);memcpy(r.lower,s_roles.lower.data(),8);
    xSemaphoreGive(s_state_mutex);return r;
}
int zigbee_coord_roles_set(uint32_t expected,const uint8_t upper[8],const uint8_t lower[8]) {
    if(!upper||!lower)return 400;
    if(!s_state_mutex)return 503;
    ciq::Ieee u{},l{};memcpy(u.data(),upper,8);memcpy(l.data(),lower,8);
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    int result=503;
    if(s_roles_storage_ok) {
        ciq::ImmersionRoles candidate{};
        if(expected!=s_roles.revision||expected==UINT32_MAX)result=409;
        else if(!ciq::next_roles(s_roles,expected,u,l,candidate))result=400;
        else if((u!=s_roles.upper&&!ciq::empty_ieee(u)&&!verified_moes_locked(u))||
                (l!=s_roles.lower&&!ciq::empty_ieee(l)&&!verified_moes_locked(l)))result=400;
        else {
            const auto b=ciq::encode_roles(candidate);nvs_handle_t h;
            auto e=nvs_open(roles_ns,NVS_READWRITE,&h);
            if(e==ESP_OK){
                e=nvs_set_blob(h,roles_key,b.data(),b.size());
                if(e==ESP_OK)e=nvs_commit(h);
                nvs_close(h);
            }
            if(e==ESP_OK){
                // Re-run setup only for devices newly assigned after this transaction.
                for(size_t i=0;i<s_inventory.count();++i){
                    const auto& id=s_inventory.at(i)->ieee;
                    const bool was=id==s_roles.upper||id==s_roles.lower;
                    const bool assigned=id==candidate.upper||id==candidate.lower;
                    if(assigned&&!was)s_setup[i]=ciq::SetupProgress{};
                }
                s_roles=candidate;result=200;
            }
            else s_roles_storage_ok=false; // uncertain persistence: require recovery/reload
        }
    }
    xSemaphoreGive(s_state_mutex);return result;
}

// ── Pair window countdown timer callback ───────────────────────
static void pair_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    if (s_pair.remaining_s > 0) {
        s_pair.remaining_s--;
    }
    if (s_pair.remaining_s == 0) {
        s_pair.open = false;
        if (s_pair_timer) {
            xTimerStop(s_pair_timer, 0);
        }
        ESP_LOGI(TAG, "Permit join window expired");
    }
    xSemaphoreGive(s_state_mutex);
}

// ── Device join handler ────────────────────────────────────────

static void handle_device_joined(uint16_t short_addr, const uint8_t *ieee)
{
    if(!ieee)return;
    ciq::Ieee id{};memcpy(id.data(),ieee,8);
    if(!ciq::valid_ieee(id)||!short_addr||short_addr>=0xfff8)return;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    const bool added=s_inventory.announce(id,short_addr,static_cast<uint64_t>(esp_timer_get_time()/1000));
    if(added)for(size_t i=0;i<s_inventory.count();++i) {
        const auto& d=*s_inventory.at(i);
        if(d.ieee==id||!d.address_known) {
            s_meters[i]=ciq::MeterState{};
            s_last_identity[i]=0;s_poll_phase[i]=0;s_setup[i]=ciq::SetupProgress{};
        }
    }
    // Rejoins refresh a known identity; reused short addresses never transfer ownership.
    for(int i=0;i<SWITCH_COUNT;++i)if(s_sw[i].paired) {
        if(memcmp(s_sw[i].ieee,ieee,8)==0) {
            s_sw[i].short_addr=short_addr;s_sw[i].state_known=false;
        } else if(s_sw[i].short_addr==short_addr) {
            s_sw[i].short_addr=0xffff;s_sw[i].state_known=false;
        }
    }
    xSemaphoreGive(s_state_mutex);
    if(!added)ESP_LOGW(TAG,"Discovery inventory full");
    // No implicit slot assignment, binding or control on joining.
}

unsigned zigbee_coord_inventory(unsigned offset,zb_discovered_t* out,unsigned limit,unsigned* total) {
    if(!s_state_mutex||!out||!total)return 0;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    *total=static_cast<unsigned>(s_inventory.count());
    unsigned count=0;
    while(count<limit&&offset<*total) {
        const auto& d=*s_inventory.at(offset++);
        auto& dst=out[count++];
        memcpy(dst.ieee,d.ieee.data(),8);
        dst.short_addr=d.address;dst.address_known=d.address_known;dst.announced_ms=d.announced_ms;
    }
    xSemaphoreGive(s_state_mutex);
    return count;
}

// ── Device discovery & binding callbacks ───────────────────────

// All received attributes are tied to the IEEE identity resolved by the stack,
// not to a legacy immersion slot or an unverified short address.
// The vendored SDK v2 compatibility callback returns native EZB address modes
// (observed on hardware: SHORT=2), not the legacy ZCL address-type enumeration
// (SHORT=0, SRC_ID_GPD=2). Interpret only native unicast source modes here.
// Verify both directions against the stack; callers still require inventory match.
static bool resolve_zcl_source(const esp_zb_zcl_addr_t& src,uint16_t& addr,ciq::Ieee& ieee){
    if(src.addr_type==EZB_ADDR_MODE_SHORT){
        addr=src.u.short_addr;
        if(!addr||addr>=0xfff8)return false;
        esp_zb_ieee_address_by_short(addr,ieee.data());
    }else if(src.addr_type==EZB_ADDR_MODE_EXT){
        memcpy(ieee.data(),src.u.ieee_addr,8);
        if(!ciq::valid_ieee(ieee))return false;
        addr=esp_zb_address_short_by_ieee(ieee.data());
    }else return false;
    if(!addr||addr>=0xfff8||!ciq::valid_ieee(ieee))return false;
    ciq::Ieee resolved{};
    esp_zb_ieee_address_by_short(addr,resolved.data());
    return resolved==ieee&&esp_zb_address_short_by_ieee(ieee.data())==addr;
}
static void accept_meter_attribute(const esp_zb_zcl_addr_t& src,uint8_t ep,uint8_t dst,
                                   uint16_t cluster,const esp_zb_zcl_attribute_t& attr,ciq::MeterOrigin origin) {
    const bool identity=cluster==ciq::zcl_basic&&(attr.id==4||attr.id==5);
    if(identity){
        ++s_identity_diag[ZB_ID_BASIC_ATTRIBUTES];
        s_identity_diag[ZB_ID_LAST_SRC_TYPE]=src.addr_type;
        s_identity_diag[ZB_ID_LAST_SRC_EP]=ep;
        s_identity_diag[ZB_ID_LAST_DST_EP]=dst;
        s_identity_diag[ZB_ID_LAST_ATTR_ID]=attr.id;
        s_identity_diag[ZB_ID_LAST_ATTR_TYPE]=attr.data.type;
        s_identity_diag[ZB_ID_LAST_ATTR_SIZE]=attr.data.size;
        s_identity_diag[ZB_ID_LAST_FIRST_BYTE]=attr.data.value&&attr.data.size?*static_cast<const uint8_t*>(attr.data.value):256;
    }
    if(ep!=1||dst!=COORD_ENDPOINT){
        if(identity)++s_identity_diag[ZB_ID_ENDPOINT_REJECTED];
        return;
    }
    if(src.addr_type!=EZB_ADDR_MODE_SHORT&&src.addr_type!=EZB_ADDR_MODE_EXT){
        if(identity)++s_identity_diag[ZB_ID_ADDRESS_REJECTED];
        return;
    }
    uint16_t addr=0xffff;ciq::Ieee ieee{};
    if(!resolve_zcl_source(src,addr,ieee)){if(identity)++s_identity_diag[ZB_ID_IEEE_REJECTED];return;}
    const auto now=static_cast<uint64_t>(esp_timer_get_time()/1000);
    bool matched=false;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    for(size_t i=0;i<s_inventory.count();++i) {
        const auto& d=*s_inventory.at(i);
        if(d.address_known&&d.address==addr&&d.ieee==ieee) {
            matched=true;
            auto& state=s_meters[i];
            const bool accepted=ciq::meter_attribute(state,cluster,attr.id,attr.data.type,
                                 attr.data.value,attr.data.size,now);
            if(identity)++s_identity_diag[accepted?ZB_ID_PARSER_ACCEPTED:ZB_ID_PARSER_REJECTED];
            if(state.moes()&&attr.data.value&&ciq::meter_schema(cluster,attr.id,attr.data.type,attr.data.size)){
                ciq::MeterRecord r;r.ieee=ieee;r.boot=ciqdiag::history_error==ESP_OK?ciqdiag::history.total:0;
                r.seq=++s_meter_seq;r.rx_ms=now;r.queue_drops=s_meter_drops.load();r.role_revision=s_roles.revision;
                r.role=uint8_t(!s_roles_storage_ok?ciq::MeterRole::unknown:ieee==s_roles.upper?ciq::MeterRole::upper:
                    ieee==s_roles.lower?ciq::MeterRole::lower:ciq::MeterRole::unassigned);
                r.origin=uint8_t(origin);r.cluster=cluster;r.attribute=attr.id;r.type=attr.data.type;r.width=uint8_t(attr.data.size);
                r.flags=(accepted?ciq::meter_accepted:0)|(state.unit_known?ciq::meter_unit_known:0)|
                    (state.unit_known&&state.kwh?ciq::meter_unit_kwh:0);
                memcpy(r.raw.data(),attr.data.value,r.width);r.scale=ciq::meter_record_scale(state,cluster,attr.id);
                if(!r.boot||!s_meter_archive||xQueueSend(s_meter_archive,&r,0)!=pdTRUE)++s_meter_drops;
            }
            break;
        }
    }
    xSemaphoreGive(s_state_mutex);
    if(identity&&!matched)++s_identity_diag[ZB_ID_INVENTORY_REJECTED];
}
static bool tapiq_model_verified(size_t i) {
    return strcmp(s_meters[i].manufacturer,"Freeman")==0&&
           strcmp(s_meters[i].model,"TapIQ-Research")==0;
}
static esp_err_t accept_tapiq(const esp_zb_zcl_custom_cluster_command_message_t& m) {
    ++s_identity_diag[ZB_ID_CUSTOM_RECEIVED];
    s_identity_diag[ZB_ID_CUSTOM_SRC_TYPE]=m.info.src_address.addr_type;
    s_identity_diag[ZB_ID_CUSTOM_SRC_EP]=m.info.src_endpoint;
    s_identity_diag[ZB_ID_CUSTOM_DST_EP]=m.info.dst_endpoint;
    if(m.info.status!=ESP_ZB_ZCL_STATUS_SUCCESS||m.info.cluster!=tapiq::sample_cluster||
       m.info.src_endpoint!=1||m.info.dst_endpoint!=COORD_ENDPOINT||
       !m.data.value||m.data.size<2||m.data.size>62){
        ++s_identity_diag[ZB_ID_CUSTOM_HEADER_REJECTED];return ESP_ERR_INVALID_ARG;
    }
    uint16_t addr=0xffff;ciq::Ieee ieee{};
    if(!resolve_zcl_source(m.info.src_address,addr,ieee)){
        ++s_identity_diag[ZB_ID_CUSTOM_ADDRESS_REJECTED];return ESP_ERR_INVALID_ARG;
    }
    const auto* bytes=static_cast<const uint8_t*>(m.data.value);
    if(size_t(bytes[0])+1!=m.data.size){++s_identity_diag[ZB_ID_CUSTOM_DECODE_REJECTED];return ESP_ERR_INVALID_ARG;}
    const auto command=m.info.command.id;
    if(command==iqclock::response_cmd){
        iqclock::Response response;
        if(!s_clock_replies||!iqclock::decode_response(bytes+1,bytes[0],response))return ESP_ERR_INVALID_ARG;
        bool verified=false;
        xSemaphoreTake(s_state_mutex,portMAX_DELAY);
        for(size_t i=0;i<s_inventory.count();++i){
            const auto& d=*s_inventory.at(i);
            if(d.address_known&&d.address==addr&&d.ieee==ieee&&tapiq_model_verified(i)){verified=true;break;}
        }
        xSemaphoreGive(s_state_mutex);
        if(!verified)return ESP_ERR_INVALID_STATE;
        const ClockReply item{ieee,response};
        return xQueueSend(s_clock_replies,&item,0)==pdTRUE?ESP_OK:ESP_ERR_NO_MEM;
    }
    if(command==tapota::response_cmd){
        tapota::Message reply;
        if(!tapota::decode(bytes+1,bytes[0],reply)||!reply.response||!s_tapota_replies)return ESP_ERR_INVALID_ARG;
        bool verified=false;
        xSemaphoreTake(s_state_mutex,portMAX_DELAY);
        for(size_t i=0;i<s_inventory.count();++i){
            const auto& d=*s_inventory.at(i);
            if(d.address_known&&d.address==addr&&d.ieee==ieee&&tapiq_model_verified(i)){verified=true;break;}
        }
        xSemaphoreGive(s_state_mutex);
        if(!verified)return ESP_ERR_INVALID_STATE;
        const TapOtaReply item{ieee,reply};
        return xQueueSend(s_tapota_replies,&item,0)==pdTRUE?ESP_OK:ESP_ERR_NO_MEM;
    }
    tapiq::SamplePart sample{};tapiq::WireAmbient ambient{};tapiq::WireEvent event{};
    const bool decoded=command==tapiq::sample_command?tapiq::decode_sample(bytes+1,bytes[0],sample):
        command==tapiq::ambient_command?tapiq::decode_ambient(bytes+1,bytes[0],ambient):
        command==2?tapiq::decode_event(bytes+1,bytes[0],event):false;
    if(!decoded){++s_identity_diag[ZB_ID_CUSTOM_DECODE_REJECTED];return ESP_ERR_INVALID_ARG;}
    const auto now=static_cast<uint64_t>(esp_timer_get_time()/1000);
    bool accepted=false,fresh=false;ciq::TapRaw raw;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    for(size_t i=0;i<s_inventory.count();++i){
        const auto& d=*s_inventory.at(i);
        if(d.address_known&&d.address==addr&&d.ieee==ieee&&tapiq_model_verified(i)){
            auto& receiver=s_tapiq[i];const auto before=receiver.snapshot();
            accepted=command==tapiq::sample_command?receiver.sample(sample,now):
                     command==tapiq::ambient_command?receiver.ambient(ambient,now):receiver.event(event,now);
            const auto& after=receiver.snapshot();
            if(accepted&&command==tapiq::sample_command&&after.sample_known&&
                (!before.sample_known||before.sample.boot!=after.sample.boot||before.sample.seq!=after.sample.seq)){
                fresh=true;raw.kind=1;raw.sample=after.sample;
            }else if(accepted&&command==tapiq::ambient_command&&after.ambient_known&&
                (!before.ambient_known||before.ambient.boot!=after.ambient.boot||before.ambient.ms!=after.ambient.ms)){
                fresh=true;raw.kind=3;raw.ambient=after.ambient;
            }
            if(fresh){raw.ieee=ieee;raw.c6_rx_ms=now;raw.gaps=after.gaps;raw.abandoned=after.abandoned;}
            break;
        }
    }
    xSemaphoreGive(s_state_mutex);
    if(fresh){
        raw.forward_seq=++s_raw_seq;raw.queue_drops=s_raw_drops.load();
        raw.c6_boot=ciqdiag::history_error==ESP_OK?ciqdiag::history.total:0;
        if(!raw.c6_boot||!s_tap_raw||xQueueSend(s_tap_raw,&raw,0)!=pdTRUE)++s_raw_drops;
    }
    // Callback never writes flash or UART; leaf retries until durable S3 ACK.
    if(accepted&&command==2){
        const ciq::TapEventRecord r{ieee,event};
        if(!s_tap_events||xQueueSend(s_tap_events,&r,0)!=pdTRUE)return ESP_ERR_NO_MEM;
    }
    ++s_identity_diag[accepted?ZB_ID_CUSTOM_ACCEPTED:ZB_ID_CUSTOM_UNACCEPTED];
    return accepted?ESP_OK:ESP_ERR_INVALID_STATE;
}
uint32_t ciq::tap_raw_queue_drops(){return s_raw_drops.load();}
uint32_t zigbee_coord_meter_archive_drops(void){return s_meter_drops.load();}
static void meter_archive_forward_task(void*){
    for(;;){
        ciq::MeterRecord r;if(xQueueReceive(s_meter_archive,&r,portMAX_DELAY)!=pdTRUE)continue;
        ciq::MeterBytes bytes{};char hex[137],line[190];
        if(!ciq::encode_meter_record(r,bytes)){++s_meter_drops;continue;}
        ciq::meter_hex(bytes,hex);
        std::snprintf(line,sizeof(line),"{\"type\":\"meter_raw_v1\",\"frame\":\"%s\"}",hex);
        uart_proxy_send(line);
    }
}
static void tap_raw_forward_task(void*){
    for(;;){
        ciq::TapRaw r;if(xQueueReceive(s_tap_raw,&r,portMAX_DELAY)!=pdTRUE)continue;
        char hex[347],line[400];
        if(!ciq::raw_hex(r,hex)){++s_raw_drops;continue;}
        std::snprintf(line,sizeof(line),"{\"type\":\"tap_raw_v1\",\"frame\":\"%s\"}",hex);
        uart_proxy_send(line);
    }
}
static void tap_event_forward_task(void*){
    for(;;){
        ciq::TapEventRecord r;
        if(xQueueReceive(s_tap_events,&r,portMAX_DELAY)!=pdTRUE)continue;
        char hex[103],line[160];ciq::tap_record_hex(r,hex);
        std::snprintf(line,sizeof(line),"{\"type\":\"tap_event_v1\",\"frame\":\"%s\"}",hex);
        uart_proxy_send(line);
    }
}
bool ciq::tap_event_acknowledge(const char* text){
    TapEventRecord r;if(!parse_tap_record(text,r)||!s_state_mutex)return false;
    if(!esp_zb_lock_acquire(pdMS_TO_TICKS(100)+1))return false;
    uint16_t address=0xffff;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    if(s_coord_ready)for(size_t i=0;i<s_inventory.count();++i){
        const auto& d=*s_inventory.at(i);const auto& v=s_tapiq[i].snapshot();
        if(d.address_known&&d.ieee==r.ieee&&tapiq_model_verified(i)&&v.event_known&&
            same_event(r,TapEventRecord{d.ieee,v.event})){address=d.address;break;}
    }
    xSemaphoreGive(s_state_mutex);
    Ieee current{};
    if(address&&address<0xfff8)esp_zb_ieee_address_by_short(address,current.data());
    if(current!=r.ieee){esp_zb_lock_release();return false;}
    const auto frame=tapiq::encode_ack(r.event.key);uint8_t octets[31]{30};
    memcpy(octets+1,frame.data(),frame.size());
    esp_zb_zcl_custom_cluster_cmd_req_t cmd{};
    cmd.zcl_basic_cmd.dst_addr_u.addr_short=address;
    cmd.zcl_basic_cmd.dst_endpoint=1;cmd.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
    cmd.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
    cmd.profile_id=0x0104;cmd.cluster_id=tapiq::sample_cluster;
    cmd.direction=ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI;cmd.custom_cmd_id=5;
    cmd.data.type=ESP_ZB_ZCL_ATTR_TYPE_OCTET_STRING;cmd.data.size=sizeof(octets);cmd.data.value=octets;
    const auto tsn=esp_zb_zcl_custom_cluster_cmd_req(&cmd);esp_zb_lock_release();return tsn!=0xff;
}
bool ciq::tap_clock_exchange(unsigned index,Ieee& ieee,iqclock::Response& response){
    // Called only by the serialized internal UART request dispatcher.
    if(!s_clock_replies||!s_state_mutex)return false;
    ClockReply stale;while(xQueueReceive(s_clock_replies,&stale,0)==pdTRUE){}
    if(!esp_zb_lock_acquire(pdMS_TO_TICKS(100)+1))return false;
    uint16_t address=0xffff;Ieee target{};
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    const auto* d=s_inventory.at(index);
    if(s_coord_ready&&d&&d->address_known&&tapiq_model_verified(index)){address=d->address;target=d->ieee;}
    xSemaphoreGive(s_state_mutex);
    Ieee current{};
    if(address&&address<0xfff8)esp_zb_ieee_address_by_short(address,current.data());
    if(!valid_ieee(target)||current!=target){esp_zb_lock_release();return false;}
    uint64_t nonce=(uint64_t(esp_random())<<32)|esp_random();if(!nonce)nonce=1;
    const auto frame=iqclock::request(nonce);uint8_t octets[14]{13};
    memcpy(octets+1,frame.data(),frame.size());
    esp_zb_zcl_custom_cluster_cmd_req_t cmd{};
    cmd.zcl_basic_cmd.dst_addr_u.addr_short=address;
    cmd.zcl_basic_cmd.dst_endpoint=1;cmd.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
    cmd.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;cmd.profile_id=0x0104;
    cmd.cluster_id=tapiq::sample_cluster;cmd.direction=ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI;
    cmd.custom_cmd_id=iqclock::request_cmd;cmd.data.type=ESP_ZB_ZCL_ATTR_TYPE_OCTET_STRING;
    cmd.data.size=sizeof(octets);cmd.data.value=octets;
    const auto tsn=esp_zb_zcl_custom_cluster_cmd_req(&cmd);esp_zb_lock_release();
    if(tsn==0xff)return false;
    const int64_t deadline=esp_timer_get_time()+750000;
    for(;;){
        const auto remaining=deadline-esp_timer_get_time();if(remaining<=0)return false;
        ClockReply item;
        if(xQueueReceive(s_clock_replies,&item,pdMS_TO_TICKS((remaining+999)/1000)+1)!=pdTRUE)return false;
        if(item.ieee==target&&item.response.nonce==nonce){ieee=target;response=item.response;return true;}
    }
}
bool ciq::tapota_exchange(const ciq::Ieee& ieee,const tapota::Message& request,tapota::Message& response){
    if(!s_tapota_replies||!s_state_mutex||!ciq::valid_ieee(ieee)||request.response)return false;
    tapota::Frame frame;if(!tapota::encode(request,frame))return false;
    TapOtaReply discarded;
    while(xQueueReceive(s_tapota_replies,&discarded,0)==pdTRUE){}
    if(!esp_zb_lock_acquire(pdMS_TO_TICKS(100)+1))return false;
    uint16_t address=0xffff;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    if(s_coord_ready)for(size_t i=0;i<s_inventory.count();++i){
        const auto& d=*s_inventory.at(i);
        if(d.address_known&&d.ieee==ieee&&tapiq_model_verified(i)){address=d.address;break;}
    }
    xSemaphoreGive(s_state_mutex);
    ciq::Ieee current{};
    if(address<0xfff8&&address)esp_zb_ieee_address_by_short(address,current.data());
    if(current!=ieee){esp_zb_lock_release();return false;}
    uint8_t octets[62]{};octets[0]=static_cast<uint8_t>(frame.size);
    memcpy(octets+1,frame.bytes.data(),frame.size);
    esp_zb_zcl_custom_cluster_cmd_req_t cmd{};
    cmd.zcl_basic_cmd.dst_addr_u.addr_short=address;
    cmd.zcl_basic_cmd.dst_endpoint=1;cmd.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
    cmd.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
    cmd.profile_id=0x0104;cmd.cluster_id=tapiq::sample_cluster;
    cmd.direction=ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI;
    cmd.custom_cmd_id=tapota::request_cmd;
    cmd.data.type=ESP_ZB_ZCL_ATTR_TYPE_OCTET_STRING;
    cmd.data.size=static_cast<uint16_t>(frame.size+1);cmd.data.value=octets;
    esp_zb_zcl_custom_cluster_cmd_req(&cmd);
    esp_zb_lock_release();
    // No stack lock while waiting. The outer UART request timeout is 2500 ms.
    const int64_t deadline=esp_timer_get_time()+1500000;
    for(;;){
        const auto remaining=deadline-esp_timer_get_time();
        if(remaining<=0)return false;
        TapOtaReply item;
        if(xQueueReceive(s_tapota_replies,&item,pdMS_TO_TICKS((remaining+999)/1000)+1)!=pdTRUE)return false;
        const auto& m=item.message;
        if(item.ieee==ieee&&m.response&&m.request==request.request&&m.session==request.session&&m.op==request.op){
            response=m;return true;
        }
    }
}
bool ciq::tap_device_snapshot(unsigned index,ciq::TapDeviceSnapshot& out,unsigned& total){
    if(!s_state_mutex)return false;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    total=static_cast<unsigned>(s_inventory.count());
    if(index>=total){xSemaphoreGive(s_state_mutex);return false;}
    const auto& d=*s_inventory.at(index);out={};
    out.ieee=d.ieee;out.address_known=d.address_known;
    out.model_verified=tapiq_model_verified(index);
    out.now_ms=static_cast<uint64_t>(esp_timer_get_time()/1000);
    if(out.model_verified)out.data=s_tapiq[index].snapshot();
    xSemaphoreGive(s_state_mutex);return true;
}
static esp_err_t research_zcl_action(esp_zb_core_action_callback_id_t id,const void* message) {
    if(!message)return ESP_ERR_INVALID_ARG;
    if(id==ESP_ZB_CORE_CMD_CUSTOM_CLUSTER_REQ_CB_ID||id==ESP_ZB_CORE_CMD_CUSTOM_CLUSTER_RESP_CB_ID)
        return accept_tapiq(*static_cast<const esp_zb_zcl_custom_cluster_command_message_t*>(message));
    if(id==ESP_ZB_CORE_REPORT_ATTR_CB_ID) {
        const auto& m=*static_cast<const esp_zb_zcl_report_attr_message_t*>(message);
        if(m.status==ESP_ZB_ZCL_STATUS_SUCCESS)
            accept_meter_attribute(m.src_address,m.src_endpoint,m.dst_endpoint,m.cluster,m.attribute,ciq::MeterOrigin::report);
    } else if(id==ESP_ZB_CORE_CMD_READ_ATTR_RESP_CB_ID) {
        const auto& m=*static_cast<const esp_zb_zcl_cmd_read_attr_resp_message_t*>(message);
        const bool basic=m.info.cluster==ciq::zcl_basic;
        if(basic){++s_identity_diag[ZB_ID_BASIC_RESPONSES];s_identity_diag[ZB_ID_LAST_RESPONSE_STATUS]=m.info.status;}
        if(m.info.status==ESP_ZB_ZCL_STATUS_SUCCESS)
            for(auto* v=m.variables;v;v=v->next){
                if(basic){++s_identity_diag[ZB_ID_BASIC_VARIABLES];s_identity_diag[ZB_ID_LAST_ATTR_STATUS]=v->status;}
                if(v->status==ESP_ZB_ZCL_STATUS_SUCCESS)
                    accept_meter_attribute(m.info.src_address,m.info.src_endpoint,m.info.dst_endpoint,m.info.cluster,v->attribute,ciq::MeterOrigin::read_response);
            }
    } else if(id==ESP_ZB_CORE_CMD_REPORT_CONFIG_RESP_CB_ID) {
        const auto& m=*static_cast<const esp_zb_zcl_cmd_config_report_resp_message_t*>(message);
        ESP_LOGI(TAG,"Configure-report response cluster=0x%04x tsn=%u status=0x%02x",
            unsigned(m.info.cluster),unsigned(m.info.header.tsn),unsigned(m.info.status));
        for(auto* v=m.variables;v;v=v->next)
            ESP_LOGI(TAG,"  attribute=0x%04x status=0x%02x",unsigned(v->attribute_id),unsigned(v->status));
    }
    return ESP_OK;
}
bool zigbee_coord_metering(unsigned index,zb_metering_t* out,unsigned* total) {
    if(!s_state_mutex||!out||!total)return false;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    *total=static_cast<unsigned>(s_inventory.count());
    if(index>=*total){xSemaphoreGive(s_state_mutex);return false;}
    const auto& d=*s_inventory.at(index);const auto& m=s_meters[index];
    *out=zb_metering_t{};memcpy(out->ieee,d.ieee.data(),8);
    out->address_known=d.address_known;out->model_verified=m.moes();
    memcpy(out->manufacturer,m.manufacturer,sizeof(out->manufacturer));
    memcpy(out->model,m.model,sizeof(out->model));
    out->now_ms=static_cast<uint64_t>(esp_timer_get_time()/1000);
    for(size_t i=0;i<ZB_ID_COUNT;++i)out->identity_diag[i]=s_identity_diag[i].load();
    const auto now=out->now_ms;
    const ciq::MeterValue raw[]={m.relay,m.volts,m.amps,m.watts,m.wh};
    const ciq::Scale scales[]={{1,1},m.voltage_scale,m.current_scale,m.power_scale,m.energy_scale};
    const double values[]={m.relay.fresh(now,20000)?double(m.relay.raw):NAN,
        m.voltage_v(now),m.current_a(now),m.power_w(now),m.energy_kwh(now)};
    for(size_t i=0;i<5;++i) {
        out->fields[i]={raw[i].known,raw[i].raw,raw[i].ms,scales[i].multiplier,
            scales[i].divisor,d.address_known&&m.moes()?values[i]:NAN};
    }
    xSemaphoreGive(s_state_mutex);return true;
}

// Best-effort configuration of explicitly assigned, interviewed devices.
// Requests are separated by the scheduler; receipt and reporting are not
// inferred from submission or TSN allocation.
static void research_bind_result(esp_zb_zdp_status_t status,void*) {
    ESP_LOGI(TAG,"Research bind response status=0x%02x",unsigned(status));
}
static void send_setup_step(uint8_t step,uint16_t address,const ciq::Ieee& ieee) {
    if(step==0) {
        auto attrs=ciq::tuya_basic_read;
        esp_zb_zcl_read_attr_cmd_t req{};
        req.zcl_basic_cmd.dst_addr_u.addr_short=address;
        req.zcl_basic_cmd.dst_endpoint=1;req.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
        req.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
        req.clusterID=ciq::zcl_basic;req.attr_number=attrs.size();req.attr_field=attrs.data();
        esp_zb_zcl_read_attr_cmd_req(&req);
        return;
    }
    if(step<=3) {
        esp_zb_zdo_bind_req_param_t req{};
        memcpy(req.src_address,ieee.data(),8);req.src_endp=1;
        req.cluster_id=ciq::bind_clusters[step-1];req.req_dst_addr=address;
        req.dst_addr_mode=ESP_ZB_ZDO_BIND_DST_ADDR_MODE_64_BIT_EXTENDED;
        esp_zb_get_long_address(req.dst_address_u.addr_long);req.dst_endp=COORD_ENDPOINT;
        esp_zb_zdo_device_bind_req(&req,research_bind_result,nullptr);
        return;
    }
    if(step>8)return;
    const auto& spec=s_reporting.records[step-4];
    if(!ciq::valid_report(spec))return;
    uint16_t unsigned_change=static_cast<uint16_t>(spec.change);
    int16_t signed_change=static_cast<int16_t>(spec.change);
    esp_zb_uint48_t energy_change{};
    energy_change.low=static_cast<uint32_t>(spec.change);
    energy_change.high=static_cast<uint16_t>(spec.change>>32);
    esp_zb_zcl_config_report_record_t record{};
    record.direction=ESP_ZB_ZCL_REPORT_DIRECTION_SEND;
    record.attributeID=spec.attribute;record.attrType=spec.type;
    record.min_interval=spec.min_s;record.max_interval=spec.max_s;
    if(spec.type==0x21)record.reportable_change=&unsigned_change;
    else if(spec.type==0x29)record.reportable_change=&signed_change;
    else if(spec.type==0x25)record.reportable_change=&energy_change;
    // Discrete relay boolean has no reportable-change field.
    esp_zb_zcl_config_report_cmd_t req{};
    req.zcl_basic_cmd.dst_addr_u.addr_short=address;
    req.zcl_basic_cmd.dst_endpoint=1;req.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
    req.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
    req.direction=ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV;
    req.clusterID=spec.cluster;req.record_number=1;req.record_field=&record;
    const auto tsn=esp_zb_zcl_config_report_cmd_req(&req);
    ESP_LOGI(TAG,"Configure reporting submitted cluster=0x%04x attr=0x%04x tsn=%u",
        unsigned(spec.cluster),unsigned(spec.attribute),unsigned(tsn));
}
static bool try_setup_step(size_t& next,uint64_t now) {
    bool ready=false;zigbee_coord_get_network_info(nullptr,nullptr,&ready);
    if(!ready||!esp_zb_lock_acquire(pdMS_TO_TICKS(100)))return false;
    uint16_t address=0xffff;ciq::Ieee ieee{};uint8_t step=255;
    xSemaphoreTake(s_state_mutex,portMAX_DELAY);
    const size_t n=s_inventory.count();
    if(s_coord_ready&&s_roles_storage_ok&&n)for(size_t j=0;j<n;++j) {
        const size_t i=next++%n;const auto& d=*s_inventory.at(i);
        if(!d.address_known||!s_meters[i].moes()||
           (d.ieee!=s_roles.upper&&d.ieee!=s_roles.lower)||!s_setup[i].due(now))continue;
        auto candidate=d.ieee;
        if(esp_zb_address_short_by_ieee(candidate.data())!=d.address)continue;
        ieee=candidate;address=d.address;step=s_setup[i].next;s_setup[i].submitted(now);break;
    }
    xSemaphoreGive(s_state_mutex);
    if(step!=255)send_setup_step(step,address,ieee);
    esp_zb_lock_release();return step!=255;
}

// Read-only polling fallback. One request per scheduler pass; no command
// changes relay state. Only the exact interviewed TS0001 fingerprint gets
// electrical reads. Other devices get a bounded Basic identity query.
static void metering_poll_task(void*) {
    size_t next=0,setup_next=0;bool setup_turn=false;
    static uint16_t identity[]={0x0004,0x0005};
    static uint16_t relay[]={0x0000};
    static uint16_t electrical[]={0x0505,0x0508,0x050b};
    static uint16_t meter[]={0x0000};
    static uint16_t ac_scale[]={0x0600,0x0601,0x0602,0x0603,0x0604,0x0605};
    static uint16_t energy_scale[]={0x0300,0x0301,0x0302};
    for(;;) {
        vTaskDelay(pdMS_TO_TICKS(1000)+1);
        uint16_t address=0xffff,cluster=0;ciq::Ieee ieee{};
        uint16_t* attrs=nullptr;uint8_t count=0;
        const auto now=static_cast<uint64_t>(esp_timer_get_time()/1000);
        setup_turn=!setup_turn;
        if(setup_turn&&try_setup_step(setup_next,now))continue;
        xSemaphoreTake(s_state_mutex,portMAX_DELAY);
        const size_t n=s_inventory.count();
        if(s_coord_ready&&n)for(size_t j=0;j<n;++j) {
            const size_t i=next++%n;const auto& d=*s_inventory.at(i);
            if(!d.address_known)continue;
            auto& m=s_meters[i];
            if(!m.moes()) {
                if(s_last_identity[i]&&now-s_last_identity[i]<60000)continue;
                s_last_identity[i]=now;cluster=ciq::zcl_basic;attrs=identity;count=2;
            } else {
                switch(s_poll_phase[i]++%6) {
                    case 0:case 3:cluster=ciq::zcl_onoff;attrs=relay;count=1;break;
                    case 1:case 4:cluster=ciq::zcl_electrical;attrs=electrical;count=3;break;
                    case 2:cluster=ciq::zcl_meter;attrs=meter;count=1;break;
                    default:
                        // Alternate scale groups every full cycle.
                        if((s_poll_phase[i]/6)%2) {cluster=ciq::zcl_electrical;attrs=ac_scale;count=6;}
                        else {cluster=ciq::zcl_meter;attrs=energy_scale;count=3;}
                        break;
                }
            }
            address=d.address;ieee=d.ieee;break;
        }
        xSemaphoreGive(s_state_mutex);
        if(!attrs)continue;
        const bool basic=cluster==ciq::zcl_basic;
        if(basic)++s_identity_diag[ZB_ID_SELECTED];
        if(!esp_zb_lock_acquire(pdMS_TO_TICKS(1000))){
            if(basic)++s_identity_diag[ZB_ID_LOCK_FAILED];
            continue;
        }
        // Check identity again under the Zigbee lock before routing.
        if(esp_zb_address_short_by_ieee(ieee.data())==address) {
            esp_zb_zcl_read_attr_cmd_t req{};
            req.zcl_basic_cmd.dst_addr_u.addr_short=address;
            req.zcl_basic_cmd.dst_endpoint=1;req.zcl_basic_cmd.src_endpoint=COORD_ENDPOINT;
            req.address_mode=ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
            req.clusterID=cluster;req.attr_number=count;req.attr_field=attrs;
            const auto tsn=esp_zb_zcl_read_attr_cmd_req(&req);
            if(basic){++s_identity_diag[ZB_ID_SUBMITTED];s_identity_diag[ZB_ID_LAST_TSN]=tsn;}
        }else if(basic)++s_identity_diag[ZB_ID_ADDRESS_MISMATCH];
        esp_zb_lock_release();
    }
}

// ── Zigbee signal handler ──────────────────────────────────────
// Called by the Zigbee stack for all network events.

static void bdb_start_top_level_commissioning_cb(uint8_t mode_mask)
{
    esp_zb_bdb_start_top_level_commissioning(mode_mask);
}

void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal_struct)
{
    uint32_t *p_sg_p     = signal_struct->p_app_signal;
    esp_err_t err_status = signal_struct->esp_err_status;
    esp_zb_app_signal_type_t sig_type = (esp_zb_app_signal_type_t)*p_sg_p;

    switch (sig_type) {

    case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Zigbee stack initialized — starting BDB initialization");
        esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
        break;

    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (err_status == ESP_OK) {
            ESP_LOGI(TAG, "Device started up in %s factory-reset mode",
                     esp_zb_bdb_is_factory_new() ? "" : "non");
            if (esp_zb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "Forming Zigbee network on Channel 11");
                esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_FORMATION);
            } else {
                uint8_t cur_ch = esp_zb_get_current_channel();
                uint16_t pan   = esp_zb_get_pan_id();
                ESP_LOGI(TAG, "Coordinator restored from NVS (channel %d  PAN 0x%04X)", cur_ch, pan);
                xSemaphoreTake(s_state_mutex,portMAX_DELAY);
                s_coord_ready=true;s_pan_id=pan;s_channel=cur_ch;
                xSemaphoreGive(s_state_mutex);
                ESP_LOGI(TAG,"Restored network preserved on channel %u",unsigned(cur_ch));
            }
        } else {
            ESP_LOGE(TAG, "BDB initialization failed: %s", esp_err_to_name(err_status));
        }
        break;

    case ESP_ZB_BDB_SIGNAL_FORMATION:
        if (err_status == ESP_OK) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_coord_ready = true;
            s_pan_id      = esp_zb_get_pan_id();
            s_channel     = esp_zb_get_current_channel();
            xSemaphoreGive(s_state_mutex);
            ESP_LOGI(TAG, "Network formed successfully — channel %d  PAN 0x%04X. Ready for pairing.",
                     s_channel, s_pan_id);
        } else {
            ESP_LOGE(TAG, "Network formation failed: %s — retrying in 1s",
                     esp_err_to_name(err_status));
            esp_zb_scheduler_alarm(
                bdb_start_top_level_commissioning_cb,
                ESP_ZB_BDB_MODE_NETWORK_FORMATION, 1000);
        }
        break;

    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err_status == ESP_OK) {
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            s_coord_ready = true;
            s_pan_id      = esp_zb_get_pan_id();
            s_channel     = esp_zb_get_current_channel();
            xSemaphoreGive(s_state_mutex);
            ESP_LOGI(TAG, "Network steering complete — coordinator ready");
        }
        break;

    case ESP_ZB_NWK_SIGNAL_PERMIT_JOIN_STATUS:
        if(err_status==ESP_OK) {
            const auto* duration=static_cast<const uint8_t*>(esp_zb_app_signal_get_params(p_sg_p));
            if(!duration)break;
            xSemaphoreTake(s_state_mutex,portMAX_DELAY);
            s_pair.open=*duration!=0;s_pair.remaining_s=*duration;
            if(s_pair_timer) {
                if(s_pair.open)xTimerReset(s_pair_timer,0);
                else xTimerStop(s_pair_timer,0);
            }
            xSemaphoreGive(s_state_mutex);
        }
        break;

    case ESP_ZB_ZDO_SIGNAL_DEVICE_ANNCE: {
        if (err_status != ESP_OK) {
            ESP_LOGW(TAG, "Device announce status error: %s", esp_err_to_name(err_status));
            break;
        }
        esp_zb_zdo_signal_device_annce_params_t *params =
            (esp_zb_zdo_signal_device_annce_params_t *)esp_zb_app_signal_get_params(p_sg_p);
        if (!params) {
            ESP_LOGW(TAG, "Device announce: null params");
            break;
        }
        ESP_LOGI(TAG, "Device announce — short=0x%04X IEEE=%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X",
                 params->device_short_addr,
                 params->ieee_addr[7], params->ieee_addr[6], params->ieee_addr[5], params->ieee_addr[4],
                 params->ieee_addr[3], params->ieee_addr[2], params->ieee_addr[1], params->ieee_addr[0]);
        handle_device_joined(params->device_short_addr, params->ieee_addr);

        // Interview and binding will follow explicit device selection.
        break;
    }

    case ESP_ZB_ZDO_SIGNAL_DEVICE_UPDATE: {
        if (err_status != ESP_OK) {
            ESP_LOGW(TAG, "Device update status error: %s", esp_err_to_name(err_status));
            break;
        }
        esp_zb_zdo_signal_device_update_params_t *params =
            (esp_zb_zdo_signal_device_update_params_t *)esp_zb_app_signal_get_params(p_sg_p);
        if (!params) {
            ESP_LOGW(TAG, "Device update: null params");
            break;
        }
        ESP_LOGI(TAG, "Device update — short=0x%04X IEEE=%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X status=%d action=%d parent=0x%04X",
                 params->short_addr,
                 params->long_addr[7], params->long_addr[6], params->long_addr[5], params->long_addr[4],
                 params->long_addr[3], params->long_addr[2], params->long_addr[1], params->long_addr[0],
                 params->status, params->tc_action, params->parent_short);

        uint16_t lookup_short = esp_zb_address_short_by_ieee(params->long_addr);
        ESP_LOGI(TAG, "Address table check: IEEE -> short=0x%04X (expected 0x%04X)",
                 lookup_short, params->short_addr);
        break;
    }

    case ESP_ZB_ZDO_SIGNAL_DEVICE_AUTHORIZED: {
        if (err_status != ESP_OK) {
            ESP_LOGW(TAG, "Device authorized status error: %s", esp_err_to_name(err_status));
            break;
        }
        esp_zb_zdo_signal_device_authorized_params_t *params =
            (esp_zb_zdo_signal_device_authorized_params_t *)esp_zb_app_signal_get_params(p_sg_p);
        if (!params) {
            ESP_LOGW(TAG, "Device authorized: null params");
            break;
        }
        ESP_LOGI(TAG, "Device authorized (Trust Center authenticated) — short=0x%04X auth_status=%d",
                 params->short_addr, params->authorization_status);
        break;
    }

    case ESP_ZB_ZDO_SIGNAL_LEAVE:
        ESP_LOGW(TAG, "Device left network");
        break;

    default:
        ESP_LOGI(TAG, "Zigbee Signal 0x%02X (%d) status=%s", sig_type, sig_type, esp_err_to_name(err_status));
        break;
    }
}

// ── Zigbee task ───────────────────────────────────────────────

static void zigbee_task(void *arg)
{
    (void)arg;

    // Explicitly configure Zigbee stack datasets subsystem to use the dedicated 512KB "zigbee" partition
    esp_zigbee_set_storage_name("zigbee");

    // Initialize PSA crypto platform layer early
    ezb_plat_crypto_init();

    // Coordinator config
    esp_zb_cfg_t zb_cfg = {
        .esp_zb_role        = ESP_ZB_DEVICE_TYPE_COORDINATOR,
        .install_code_policy = false,
        .nwk_cfg = {
            .zczr_cfg = {
                .max_children = 10,
            }
        }
    };
    esp_zb_init(&zb_cfg);

    // ── Security configuration ──────────────────────────────
    // Enable network-level security (AES-128 encryption + MIC-32)
    esp_zb_secur_network_security_enable(true);

    // Still set the well-known TC key in case it's needed for TC policy
    static const uint8_t s_tc_link_key[16] = {
        0x5A, 0x69, 0x67, 0x42, 0x65, 0x65, 0x41, 0x6C,
        0x6C, 0x69, 0x61, 0x6E, 0x63, 0x65, 0x30, 0x39
    }; // "ZigBeeAlliance09"
    esp_zb_secur_TC_standard_preconfigure_key_set(s_tc_link_key);

    esp_zb_secur_link_key_exchange_required_set(false);
    ezb_secur_tcpol_set_allow_rejoins_with_well_known_key(true);

    // ── Endpoint / cluster registration ─────────────────────
    // Create standard HA On/Off switch endpoint
    // Registers Basic (Server), Identify (Server & Client), and On/Off (Client) clusters
    // so joining devices (MOES switch) find matching clusters and complete commissioning!
    esp_zb_on_off_switch_cfg_t switch_cfg = ESP_ZB_DEFAULT_ON_OFF_SWITCH_CONFIG();
    // Vendored v2 compatibility header marks add_electrical_meas_cluster as
    // ESP_ERR_NOT_SUPPORTED. Use its explicit gateway endpoint API instead
    // of aborting boot or pretending the unsupported helper registered 0x0B04.
    auto* clusters=esp_zb_zcl_cluster_list_create();
    auto* ep_list=esp_zb_ep_list_create();
    configASSERT(clusters&&ep_list);
    ESP_ERROR_CHECK(esp_zb_cluster_list_add_basic_cluster(clusters,
        esp_zb_basic_cluster_create(&switch_cfg.basic_cfg),ESP_ZB_ZCL_CLUSTER_SERVER_ROLE));
    ESP_ERROR_CHECK(esp_zb_cluster_list_add_basic_cluster(clusters,
        esp_zb_zcl_attr_list_create(ciq::zcl_basic),ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE));
    ESP_ERROR_CHECK(esp_zb_cluster_list_add_on_off_cluster(clusters,
        esp_zb_zcl_attr_list_create(ciq::zcl_onoff),ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE));
    ESP_ERROR_CHECK(esp_zb_cluster_list_add_metering_cluster(clusters,
        esp_zb_zcl_attr_list_create(ciq::zcl_meter),ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE));
    ESP_ERROR_CHECK(esp_zb_cluster_list_add_custom_cluster(clusters,
        esp_zb_zcl_attr_list_create(tapiq::sample_cluster),ESP_ZB_ZCL_CLUSTER_SERVER_ROLE));
    esp_zb_endpoint_config_t ep{};
    ep.endpoint=COORD_ENDPOINT;ep.app_profile_id=0x0104;
    ep.app_device_id=0x0005; // preserve HA profile; gateway endpoint type set by API
    ESP_ERROR_CHECK(esp_zb_ep_list_add_gateway_ep(ep_list,clusters,ep));
    ESP_ERROR_CHECK(esp_zb_device_register(ep_list));
    esp_zb_core_action_handler_register(research_zcl_action);

    // Fix Zigbee coordinator to Channel 11 (2405 MHz)
    // Matches HA/Zigbee2MQTT network channel — MOES/Tuya switches prioritize
    // their last-used channel, so matching Channel 11 ensures instant pairing.
    esp_zb_set_primary_network_channel_set(1 << 11);
    esp_zb_set_tx_power(20);

    ESP_ERROR_CHECK(esp_zb_start(false)); // false = don't erase stored network unless channel mismatch

    // Main loop — runs forever, processes Zigbee stack events
    esp_zb_stack_main_loop();
    // Should never return, but just in case:
    vTaskDelete(NULL);
}

// ── Public API ────────────────────────────────────────────────

void zigbee_coord_init(void)
{
    // Ensure dataset subsystem routes to dedicated partition
    esp_zigbee_set_storage_name("zigbee");

    s_state_mutex = xSemaphoreCreateMutex();
    configASSERT(s_state_mutex);
    s_tapota_replies=xQueueCreate(4,sizeof(TapOtaReply));
    configASSERT(s_tapota_replies);
    s_clock_replies=xQueueCreate(4,sizeof(ClockReply));
    if(!s_clock_replies)ESP_LOGE(TAG,"Clock probes unavailable");
    s_meter_archive=xQueueCreate(32,sizeof(ciq::MeterRecord));
    if(!s_meter_archive||xTaskCreate(meter_archive_forward_task,"meter_raw",3072,nullptr,3,nullptr)!=pdPASS){
        if(s_meter_archive)vQueueDelete(s_meter_archive);
        s_meter_archive=nullptr;ESP_LOGE(TAG,"Meter archive forwarding unavailable");
    }
    s_tap_raw=xQueueCreate(32,sizeof(ciq::TapRaw));
    if(!s_tap_raw||xTaskCreate(tap_raw_forward_task,"tap_raw",4096,nullptr,3,nullptr)!=pdPASS){
        s_tap_raw=nullptr;ESP_LOGE(TAG,"TapIQ raw forwarding unavailable");
    }
    s_tap_events=xQueueCreate(8,sizeof(ciq::TapEventRecord));
    if(!s_tap_events||xTaskCreate(tap_event_forward_task,"tap_forward",3072,nullptr,3,nullptr)!=pdPASS){
        s_tap_events=nullptr;ESP_LOGE(TAG,"TapIQ event forwarding unavailable");
    }
    memset(s_sw, 0, sizeof(s_sw));

    load_research_roles();
    // Restore paired switches from NVS
    for (int i = 0; i < SWITCH_COUNT; i++) {
        nvs_load_switch((switch_id_t)i);
    }

    // Initialise Zigbee platform (must be called before esp_zb_init)
    esp_zb_platform_config_t platform_cfg = {
        .radio_config = {
            .radio_mode = ZB_RADIO_MODE_NATIVE,
        },
        .host_config = {
            .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE,
        }
    };
    ESP_ERROR_CHECK(esp_zb_platform_config(&platform_cfg));

    // Zigbee task — pinned to core 0, stack 10240, priority 6
    xTaskCreatePinnedToCore(zigbee_task, "zigbee", 10240, NULL, 6, NULL, 0);

    // 1-second periodic software timer for pairing window countdown
    s_pair_timer = xTimerCreate("pair_tmr", pdMS_TO_TICKS(1000), pdTRUE, NULL, pair_timer_cb);

    if(xTaskCreate(metering_poll_task,"meter_poll",4096,nullptr,3,nullptr)!=pdPASS)
        ESP_LOGE(TAG,"Meter polling task unavailable");
    ESP_LOGI(TAG, "Zigbee coordinator task started");
}

int zigbee_coord_join_window(uint8_t seconds) {
    if(seconds>180)return 400;
    bool ready=false;zigbee_coord_get_network_info(nullptr,nullptr,&ready);
    if(!ready||!s_pair_timer)return 503;
    if(!esp_zb_lock_acquire(pdMS_TO_TICKS(1000)))return 503;
    // BDB call result means local stack accepted request, not proof a device joined.
    const auto e=seconds?esp_zb_bdb_open_network(seconds):esp_zb_bdb_close_network();
    esp_zb_lock_release();
    if(e!=ESP_OK)return 503;
    // Actual permit-join status is updated by the Zigbee signal callback.
    return 200;
}
void zigbee_coord_permit_join(switch_id_t slot,uint8_t duration_s) {
    (void)slot;
    const int status=zigbee_coord_join_window(duration_s);
    ESP_LOGI(TAG,"Discovery join-window request: %u seconds, status %d",unsigned(duration_s),status);
}

bool zigbee_coord_switch_set(switch_id_t sw, bool on)
{
    // Interim discovery-only build. Manual control restored after explicit
    // assignment and reported-state handling; no automatic safety control.
    (void)sw;(void)on;
    return false;
}

zb_switch_t zigbee_coord_switch_get(switch_id_t sw)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    zb_switch_t copy = s_sw[sw];
    xSemaphoreGive(s_state_mutex);
    return copy;
}

zb_pair_state_t zigbee_coord_pair_state(void)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    zb_pair_state_t copy = s_pair;
    xSemaphoreGive(s_state_mutex);
    return copy;
}

void zigbee_coord_clear(switch_id_t sw)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    memset(&s_sw[sw], 0, sizeof(zb_switch_t));
    xSemaphoreGive(s_state_mutex);
    nvs_clear_switch(sw);
    ESP_LOGI(TAG, "Device %s cleared", slot_name(sw));
}

void zigbee_coord_get_network_info(uint16_t *pan_id, uint8_t *channel, bool *online)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    if (pan_id)  *pan_id  = s_pan_id;
    if (channel) *channel = s_channel;
    if (online)  *online  = s_coord_ready;
    xSemaphoreGive(s_state_mutex);
}

void zigbee_coord_reset_network(void)
{
    ESP_LOGI(TAG, "Resetting Zigbee network and clearing all paired devices...");
    for (int i = 0; i < SWITCH_COUNT; i++) {
        zigbee_coord_clear((switch_id_t)i);
    }
    nvs_flash_erase_partition("zigbee");
    esp_zb_lock_acquire(portMAX_DELAY);
    esp_zb_bdb_reset_via_local_action();
    esp_zb_lock_release();
}

