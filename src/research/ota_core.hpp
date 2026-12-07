#pragma once
#include "esp_ota_ops.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/md.h"
#include <array>
#include <cstring>
#include <cstdint>

namespace iqota {
using Digest=std::array<uint8_t,32>;
// Research commissioning: allow time for manual Wi-Fi recovery and checks.
inline constexpr uint32_t trial_confirmation_window_s=600;
inline bool constant_equal(const uint8_t* a,const uint8_t* b,size_t n){
    uint8_t diff=0;for(size_t i=0;i<n;++i)diff|=a[i]^b[i];return diff==0;
}
inline bool trial_pending(){
    esp_ota_img_states_t state{};
    return esp_ota_get_state_partition(esp_ota_get_running_partition(),&state)==ESP_OK&&state==ESP_OTA_IMG_PENDING_VERIFY;
}
inline esp_err_t confirm_trial(){
    return trial_pending()?esp_ota_mark_app_valid_cancel_rollback():ESP_ERR_INVALID_STATE;
}
// An unconfirmed trial must not silently become the accepted image.
inline void trial_guard_task(void*){
    const int64_t deadline=esp_timer_get_time()+int64_t(trial_confirmation_window_s)*1000000;
    // Release the guard stack shortly after confirmation.
    while(trial_pending()&&esp_timer_get_time()<deadline)
        vTaskDelay(pdMS_TO_TICKS(1000));
    if(trial_pending()){
        ESP_LOGW("iqota","Trial not confirmed within %lu seconds; requesting rollback",
                 static_cast<unsigned long>(trial_confirmation_window_s));
        const auto e=esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE("iqota","Rollback unavailable: %s; explicit recovery required",esp_err_to_name(e));
    }
    vTaskDelete(nullptr);
}
inline void start_trial_guard(){
    if(trial_pending()){
        ESP_LOGW("iqota","Pending verification; explicit confirmation required");
        configASSERT(xTaskCreate(trial_guard_task,"ota_trial",3072,nullptr,3,nullptr)==pdPASS);
    }
}
// Callers MUST authenticate manifest and destination before begin.
// Owner serializes all methods; no networking or reboot inside writer.
class Writer {
public:
    Writer(){mbedtls_md_init(&md_);}
    ~Writer(){abort();mbedtls_md_free(&md_);}
    Writer(const Writer&)=delete;Writer& operator=(const Writer&)=delete;
    esp_err_t begin(size_t length,const Digest& digest,bool sequential=false){
        if(active_||staged_||trial_pending())return ESP_ERR_INVALID_STATE;
        if(esp_ota_get_running_partition()!=esp_ota_get_boot_partition())return ESP_ERR_INVALID_STATE;
        target_=esp_ota_get_next_update_partition(nullptr);
        if(!target_||length<256||length>target_->size)return ESP_ERR_INVALID_SIZE;
        if(target_==esp_ota_get_running_partition())return ESP_ERR_INVALID_STATE;
        mbedtls_md_free(&md_);mbedtls_md_init(&md_);
        const auto* info=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        if(!info||mbedtls_md_setup(&md_,info,0)||mbedtls_md_starts(&md_))return ESP_FAIL;
        auto e=esp_ota_begin(target_,sequential?OTA_WITH_SEQUENTIAL_WRITES:length,&handle_);if(e!=ESP_OK)return e;
        active_=true;length_=length;written_=0;expected_=digest;return ESP_OK;
    }
    esp_err_t write(const void* data,size_t n){
        if(!active_||!data||!n||n>length_-written_)return ESP_ERR_INVALID_ARG;
        auto e=esp_ota_write(handle_,data,n);
        if(e!=ESP_OK){abort();return e;}
        if(mbedtls_md_update(&md_,static_cast<const uint8_t*>(data),n)){abort();return ESP_FAIL;}
        written_+=n;return ESP_OK;
    }
    esp_err_t finish(){
        if(!active_)return ESP_ERR_INVALID_STATE;
        Digest got{};
        if(written_!=length_||mbedtls_md_finish(&md_,got.data())||
           !constant_equal(got.data(),expected_.data(),got.size())){abort();return ESP_ERR_INVALID_CRC;}
        // esp_ota_end verifies image structure and chip compatibility.
        const auto e=esp_ota_end(handle_);active_=false;if(e!=ESP_OK)return e;
        esp_app_desc_t incoming{},running{};
        if(esp_ota_get_partition_description(target_,&incoming)!=ESP_OK||
           esp_ota_get_partition_description(esp_ota_get_running_partition(),&running)!=ESP_OK||
           std::memcmp(incoming.project_name,running.project_name,sizeof(running.project_name)))return ESP_ERR_INVALID_ARG;
        staged_=true;return ESP_OK;
    }
    esp_err_t activate(){
        if(!staged_||active_||trial_pending()||esp_ota_get_boot_partition()!=esp_ota_get_running_partition())
            return ESP_ERR_INVALID_STATE;
        const auto e=esp_ota_set_boot_partition(target_);
        if(e==ESP_OK)staged_=false;
        return e;
    }
    void abort(){if(active_)esp_ota_abort(handle_);active_=false;staged_=false;written_=length_=0;target_=nullptr;}
    bool staged()const{return staged_;}
    bool active()const{return active_;}
    size_t written()const{return written_;}
    size_t length()const{return length_;}
    const Digest& digest()const{return expected_;}
private:
    mbedtls_md_context_t md_{};
    esp_ota_handle_t handle_=0;
    const esp_partition_t* target_=nullptr;
    Digest expected_{};
    size_t length_=0,written_=0;
    bool active_=false,staged_=false;
};
}
