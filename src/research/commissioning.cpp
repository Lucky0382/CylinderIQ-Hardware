#include "commissioning.hpp"
#include "commissioning_gate.hpp"
#include "uart_bridge.h"
#include "esp_log.h"
#include <cstdlib>
#include "driver/gpio.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <cstdio>

namespace ciq {
// External enclosure-mounted normally-open button, wired to GND.
// GPIO4 is reserved from OneWire and legacy button tasks remain disabled.
static constexpr gpio_num_t commissioning_pin=GPIO_NUM_4;
static CommissioningGesture gesture;
static CommissioningGate gate;
static CommissioningRequest pending;
static SemaphoreHandle_t lock=nullptr;
static void request_join_window(bool open) {
    int status=503;char* response=nullptr;
    const bool received=uart_bridge_commission_c6(open?"/research/join/open":"/research/join/close",
                                                 "",&status,&response);
    free(response);
    ESP_LOGI("commissioning","Join %s request: %s (%d)",open?"open":"close",
             received&&status==200?"accepted":"not confirmed",status);
}
static uint64_t now_ms(){return static_cast<uint64_t>(esp_timer_get_time()/1000);}
static void commissioning_task(void*) {
    for(;;) {
        if(gesture.update(gpio_get_level(commissioning_pin)==0,now_ms())) {
            uint8_t random[16];esp_fill_random(random,sizeof(random));
            char token[33]{};
            for(size_t i=0;i<sizeof(random);++i)
                snprintf(token+i*2,3,"%02x",static_cast<unsigned>(random[i]));
            xSemaphoreTake(lock,portMAX_DELAY);
            const auto now=now_ms();
            const bool browser=pending.consume(token,now);
            // Do not replace an active session on a second physical hold.
            const bool opened=!gate.active(now);
            if(opened)gate.open(token,now);
            xSemaphoreGive(lock);
            if(opened){
                // Browser request grants role editing only; never opens Zigbee joining.
                if(!browser){
                    printf("\nCIQ commissioning token (5 minutes): %s\n",token);
                    fflush(stdout);
                    request_join_window(true);
                    if(!commissioning_is_open())request_join_window(false);
                }
            }
            std::memset(token,0,sizeof(token));
        }
        xSemaphoreTake(lock,portMAX_DELAY);
        if(!gate.active(now_ms()))gate.close();
        xSemaphoreGive(lock);
        vTaskDelay(pdMS_TO_TICKS(20)+1);
    }
}
esp_err_t commissioning_init() {
    if(lock)return ESP_ERR_INVALID_STATE;
    gpio_config_t cfg{};
    cfg.pin_bit_mask=1ULL<<commissioning_pin;
    cfg.mode=GPIO_MODE_INPUT;
    cfg.pull_up_en=GPIO_PULLUP_ENABLE;
    cfg.pull_down_en=GPIO_PULLDOWN_DISABLE;
    cfg.intr_type=GPIO_INTR_DISABLE;
    const auto e=gpio_config(&cfg);if(e!=ESP_OK)return e;
    lock=xSemaphoreCreateMutex();if(!lock)return ESP_ERR_NO_MEM;
    if(xTaskCreate(commissioning_task,"commission",4096,nullptr,3,nullptr)!=pdPASS) {
        vSemaphoreDelete(lock);lock=nullptr;return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
bool commissioning_authorized(const char* token) {
    if(!lock)return false;
    xSemaphoreTake(lock,portMAX_DELAY);
    const bool ok=gate.authorize(token,now_ms());xSemaphoreGive(lock);return ok;
}
bool commissioning_is_open() {
    if(!lock)return false;
    xSemaphoreTake(lock,portMAX_DELAY);
    const bool open=gate.active(now_ms());xSemaphoreGive(lock);return open;
}
bool commissioning_request(char (&token)[33]) {
    if(!lock)return false;
    uint8_t random[16];esp_fill_random(random,sizeof(random));
    for(size_t i=0;i<sizeof(random);++i)
        snprintf(token+i*2,3,"%02x",static_cast<unsigned>(random[i]));
    xSemaphoreTake(lock,portMAX_DELAY);
    const auto now=now_ms();
    const bool ok=!gate.active(now)&&pending.request(token,now);
    xSemaphoreGive(lock);
    if(!ok)std::memset(token,0,sizeof(token));
    return ok;
}
void commissioning_close() {
    if(!lock)return;
    xSemaphoreTake(lock,portMAX_DELAY);gate.close();pending.clear();xSemaphoreGive(lock);
    request_join_window(false);
}
}
