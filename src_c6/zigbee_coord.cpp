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
#include "esp_timer.h"

#include <string.h>
#include "esp_log.h"
#include "esp_zigbee_core.h"
#include "esp_zigbee_secur.h"
#include "ha/esp_zigbee_ha_standard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "nvs.h"
#include "nvs_flash.h"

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
        if (err_status == ESP_OK) {
            uint8_t *p_dur = (uint8_t *)esp_zb_app_signal_get_params(p_sg_p);
            if (!p_dur) break;
            uint8_t dur = *p_dur;
            xSemaphoreTake(s_state_mutex, portMAX_DELAY);
            if (dur > 0) {
                if (!s_pair.open || s_pair.remaining_s == 0) {
                    s_pair.open        = true;
                    s_pair.remaining_s = dur;
                    if (!s_sw[SWITCH_TOP].paired) {
                        s_pair.target = SWITCH_TOP;
                        ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is OPEN for %d seconds — READY TO PAIR TOP SWITCH",
                                 s_pan_id, dur);
                    } else if (!s_sw[SWITCH_BOTTOM].paired) {
                        s_pair.target = SWITCH_BOTTOM;
                        ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is OPEN for %d seconds — READY TO PAIR BOTTOM SWITCH",
                                 s_pan_id, dur);
                    } else if (!s_sw[SWITCH_SHOWER].paired) {
                        s_pair.target = SWITCH_SHOWER;
                        ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is OPEN for %d seconds — READY TO PAIR SHOWER VALVE",
                                 s_pan_id, dur);
                    } else if (!s_sw[SWITCH_BATH].paired) {
                        s_pair.target = SWITCH_BATH;
                        ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is OPEN for %d seconds — READY TO PAIR BATH VALVE",
                                 s_pan_id, dur);
                    } else {
                        ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is OPEN for %d seconds (target=%s)",
                                 s_pan_id, dur, slot_name(s_pair.target));
                    }
                    if (s_pair_timer) xTimerReset(s_pair_timer, 0);
                }
            } else {
                s_pair.open        = false;
                s_pair.remaining_s = 0;
                if (s_pair_timer) xTimerStop(s_pair_timer, 0);
                ESP_LOGI(TAG, "Zigbee network (PAN 0x%04X) is CLOSED", s_pan_id);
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
    esp_zb_ep_list_t *ep_list = esp_zb_on_off_switch_ep_create(COORD_ENDPOINT, &switch_cfg);
    esp_zb_device_register(ep_list);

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
    memset(s_sw, 0, sizeof(s_sw));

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

    ESP_LOGI(TAG, "Zigbee coordinator task started");
}

void zigbee_coord_permit_join(switch_id_t slot, uint8_t duration_s)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_pair.open       = (duration_s > 0);
    s_pair.target     = slot;
    s_pair.remaining_s = duration_s;
    xSemaphoreGive(s_state_mutex);

    if (duration_s > 0 && s_pair_timer) {
        xTimerReset(s_pair_timer, 0);
    } else if (s_pair_timer) {
        xTimerStop(s_pair_timer, 0);
    }

    esp_zb_lock_acquire(portMAX_DELAY);
    if (duration_s > 0) {
        esp_err_t bdb_err = esp_zb_bdb_open_network(duration_s);
        ESP_LOGI(TAG, "Permit join open: slot=%s duration=%ds (bdb_open: %s)",
                 slot_name(slot), duration_s, esp_err_to_name(bdb_err));

        // Standard Zigbee 3.0 / Tuya Trust Center permit-joining broadcast to all routers and coordinator (0xFFFC)
        esp_zb_zdo_permit_joining_req_param_t req_param = {};
        req_param.dst_nwk_addr    = 0xFFFC;
        req_param.permit_duration = duration_s;
        req_param.tc_significance = 1; // Explicitly open Trust Center authentication policy
        esp_zb_zdo_permit_joining_req(&req_param, NULL, NULL);
    } else {
        esp_err_t bdb_err = esp_zb_bdb_close_network();
        ESP_LOGI(TAG, "Permit join closed: slot=%s (bdb_close: %s)",
                 slot_name(slot), esp_err_to_name(bdb_err));

        esp_zb_zdo_permit_joining_req_param_t req_param = {};
        req_param.dst_nwk_addr    = 0xFFFC;
        req_param.permit_duration = 0;
        req_param.tc_significance = 1;
        esp_zb_zdo_permit_joining_req(&req_param, NULL, NULL);
    }
    esp_zb_lock_release();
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

