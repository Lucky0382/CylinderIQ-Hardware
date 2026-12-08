// CylinderIQ Hub V2 — wifi_ap.cpp (ESP32-S3)
// SoftAP setup (192.168.4.1) + optional STA connection to Home Wi-Fi.

#include "wifi_ap.h"

#include <string.h>
#include <atomic>
#include <cstdio>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_s3";

static EventGroupHandle_t s_wifi_event_group;
#define AP_STARTED_BIT  BIT0
#define STA_CONNECTED_BIT BIT1

static esp_netif_t *s_ap_netif  = NULL;
static esp_netif_t *s_sta_netif = NULL;
static std::atomic<bool> s_configured{false};
static std::atomic<int> s_reason{0};
static std::atomic<uint32_t> s_disconnects{0};
static std::atomic<esp_err_t> s_connect_error{ESP_OK};
static TimerHandle_t s_sta_retry_timer = NULL;

static void sta_retry_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    ESP_LOGI(TAG, "Attempting STA reconnect to Home Wi-Fi...");
    if(!s_configured.load())return;
    const auto e=esp_wifi_connect();
    s_connect_error.store(e);
    if(e!=ESP_OK && s_sta_retry_timer)xTimerStart(s_sta_retry_timer,0);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_AP_START) {
            ESP_LOGI(TAG, "SoftAP started — SSID: %s (192.168.4.1)", WIFI_AP_SSID);
            xEventGroupSetBits(s_wifi_event_group, AP_STARTED_BIT);
        } else if (event_id == WIFI_EVENT_AP_STACONNECTED) {
            wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)event_data;
            ESP_LOGI(TAG, "AP client connected — MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                     e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4], e->mac[5]);
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            ESP_LOGW(TAG, "STA disconnected from Home Wi-Fi — will retry in 5s");
            const auto* e=static_cast<const wifi_event_sta_disconnected_t*>(event_data);
            s_reason.store(e?e->reason:0);
            ++s_disconnects;
            ESP_LOGW(TAG,"STA disconnect reason=%d",s_reason.load());
            xEventGroupClearBits(s_wifi_event_group, STA_CONNECTED_BIT);
            if (s_configured.load() && s_sta_retry_timer) {
                xTimerStart(s_sta_retry_timer, 0);
            }
        }
    } else if (event_base == IP_EVENT) {
        if (event_id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
            ESP_LOGI(TAG,"STA connected to Home Network! Local IP: " IPSTR,IP2STR(&event->ip_info.ip));
            s_connect_error.store(ESP_OK);
            if(s_sta_retry_timer)xTimerStop(s_sta_retry_timer,0);
            xEventGroupSetBits(s_wifi_event_group, STA_CONNECTED_BIT);
        } else if(event_id==IP_EVENT_STA_LOST_IP) {
            xEventGroupClearBits(s_wifi_event_group,STA_CONNECTED_BIT);
        }
    }
}

static esp_err_t nvs_save_sta_creds(const char *ssid,const char *pass){
    nvs_handle_t h;
    auto e=nvs_open("wifi",NVS_READWRITE,&h);
    if(e!=ESP_OK)return e;
    e=nvs_set_str(h,"ssid",ssid);
    if(e==ESP_OK)e=nvs_set_str(h,"pass",pass);
    if(e==ESP_OK)e=nvs_commit(h);
    nvs_close(h);return e;
}

static bool nvs_load_sta_creds(char *out_ssid, size_t ssid_len, char *out_pass, size_t pass_len)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return false;
    esp_err_t err1 = nvs_get_str(h, "ssid", out_ssid, &ssid_len);
    esp_err_t err2 = nvs_get_str(h, "pass", out_pass, &pass_len);
    nvs_close(h);
    return (err1 == ESP_OK && err2 == ESP_OK && strlen(out_ssid) > 0);
}

static esp_err_t apply_sta(const char *ssid,const char *password,bool persist){
    if(!ssid||!password||strlen(ssid)<1||strlen(ssid)>31||
       strlen(password)<8||strlen(password)>63)return ESP_ERR_INVALID_ARG;
    if(persist){
        const auto saved=nvs_save_sta_creds(ssid,password);
        if(saved!=ESP_OK)return saved;
    }
    // Stop scheduled retries while changing credentials.
    s_configured.store(false);
    if(s_sta_retry_timer)xTimerStop(s_sta_retry_timer,0);
    xEventGroupClearBits(s_wifi_event_group,STA_CONNECTED_BIT);
    wifi_mode_t mode=WIFI_MODE_NULL;
    auto e=esp_wifi_get_mode(&mode);
    if(e==ESP_OK&&mode!=WIFI_MODE_APSTA)e=esp_wifi_set_mode(WIFI_MODE_APSTA);
    wifi_config_t sta_cfg{};
    memcpy(sta_cfg.sta.ssid,ssid,strlen(ssid));
    memcpy(sta_cfg.sta.password,password,strlen(password));
    sta_cfg.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
    if(e==ESP_OK){
        // Existing connection must be torn down before replacing station config.
        esp_wifi_disconnect();
        e=esp_wifi_set_config(WIFI_IF_STA,&sta_cfg);
    }
    if(e==ESP_OK){
        s_configured.store(true);
        e=esp_wifi_connect();
        if(e!=ESP_OK&&s_sta_retry_timer)xTimerStart(s_sta_retry_timer,0);
    }
    s_connect_error.store(e);
    ESP_LOGI(TAG,"STA connect request: %s",esp_err_to_name(e));
    return e;
}
esp_err_t wifi_connect_sta(const char *ssid,const char *password){
    return apply_sta(ssid,password,true);
}
ciq_wifi_status_t wifi_get_status(void){
    ciq_wifi_status_t s{};
    s.configured=s_configured.load();
    s.disconnect_reason=s_reason.load();s.disconnect_count=s_disconnects.load();
    s.last_connect_error=s_connect_error.load();
    wifi_mode_t mode=WIFI_MODE_NULL;
    if(esp_wifi_get_mode(&mode)==ESP_OK)s.mode=static_cast<int>(mode);
    wifi_ap_record_t ap{};
    s.associated=esp_wifi_sta_get_ap_info(&ap)==ESP_OK;
    if(s.associated){s.rssi=ap.rssi;s.channel=ap.primary;}
    wifi_config_t cfg{};
    if(esp_wifi_get_config(WIFI_IF_STA,&cfg)==ESP_OK){
        memcpy(s.ssid,cfg.sta.ssid,32);s.ssid[32]=0;
    }
    uint8_t mac[6]{};
    if(esp_wifi_get_mac(WIFI_IF_STA,mac)==ESP_OK)
        snprintf(s.mac,sizeof(s.mac),"%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    esp_netif_ip_info_t info{};
    s.has_ip=s.associated&&s_sta_netif&&
        (xEventGroupGetBits(s_wifi_event_group)&STA_CONNECTED_BIT)&&
        esp_netif_get_ip_info(s_sta_netif,&info)==ESP_OK&&info.ip.addr!=0;
    if(s.has_ip)snprintf(s.ip,sizeof(s.ip),IPSTR,IP2STR(&info.ip));
    return s;
}
bool wifi_get_sta_ip(char *out_ip,size_t max_len){
    const auto s=wifi_get_status();
    if(!out_ip||!max_len||!s.has_ip)return false;
    snprintf(out_ip,max_len,"%s",s.ip);return true;
}

void wifi_ap_init(void)
{
    s_wifi_event_group = xEventGroupCreate();
    s_sta_retry_timer  = xTimerCreate("sta_retry", pdMS_TO_TICKS(5000), pdFALSE, NULL, sta_retry_timer_cb);

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }

    // 1. Create AP interface
    s_ap_netif = esp_netif_create_default_wifi_ap();

    // Set static IP 192.168.4.1 on AP interface
    esp_netif_dhcps_stop(s_ap_netif);
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip,      192, 168, 4, 1);
    IP4_ADDR(&ip_info.gw,      192, 168, 4, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(s_ap_netif, &ip_info));
    esp_netif_dhcps_start(s_ap_netif);

    // 2. Create STA interface (for Home LAN & Home Assistant)
    s_sta_netif = esp_netif_create_default_wifi_sta();

    // 3. Init WiFi driver
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_country_t country = {
        .cc = "GB",
        .schan = 1,
        .nchan = 13,
        .max_tx_power = 20,
        .policy = WIFI_COUNTRY_POLICY_MANUAL,
    };
    esp_wifi_set_country(&country);

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    // Check if saved Home Wi-Fi credentials exist
    char saved_ssid[32] = {0};
    char saved_pass[64] = {0};
    bool has_sta_creds = nvs_load_sta_creds(saved_ssid, sizeof(saved_ssid), saved_pass, sizeof(saved_pass));

    // If no Home Wi-Fi credentials, run in pure AP mode to prevent background channel hopping
    ESP_ERROR_CHECK(esp_wifi_set_mode(has_sta_creds ? WIFI_MODE_APSTA : WIFI_MODE_AP));

    // Configure AP
    wifi_config_t ap_cfg = {};
    strncpy((char *)ap_cfg.ap.ssid,     WIFI_AP_SSID,     sizeof(ap_cfg.ap.ssid));
    strncpy((char *)ap_cfg.ap.password, WIFI_AP_PASSWORD, sizeof(ap_cfg.ap.password));
    ap_cfg.ap.ssid_len       = strlen(WIFI_AP_SSID);
    ap_cfg.ap.channel        = WIFI_AP_CHANNEL;
    ap_cfg.ap.max_connection = WIFI_AP_MAX_CONN;
    ap_cfg.ap.authmode       = WIFI_AUTH_WPA2_PSK;
    ap_cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    ap_cfg.ap.pmf_cfg.required = false;
    ap_cfg.ap.pmf_cfg.capable  = false;

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N));
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Disable Wi-Fi modem sleep completely to prevent missed beacons and dropped connections
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    esp_wifi_set_max_tx_power(78);

    // Wait for AP to come up
    xEventGroupWaitBits(s_wifi_event_group, AP_STARTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "AP ready — SSID: %s — IP 192.168.4.1 (Modem sleep: DISABLED)", WIFI_AP_SSID);

    if (has_sta_creds) {
        ESP_LOGI(TAG, "Found saved Home Wi-Fi credentials for: %s. Connecting...", saved_ssid);
        const auto e=apply_sta(saved_ssid,saved_pass,false);
        s_connect_error.store(e);
    }
}
