#include "flow_gpio.hpp"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace ciq {
static FlowInput input;
static bool ready=false;
esp_err_t flow_gpio_init() {
    // GPIO13 is RTC-capable. Explicitly relinquish its RTC mux before
    // configuring the digital input, including after software OTA reset.
    ready=false;
    input=FlowInput{};
    auto err=rtc_gpio_hold_dis(GPIO_NUM_13);
    if(err==ESP_OK)err=rtc_gpio_deinit(GPIO_NUM_13);
    if(err==ESP_OK)err=gpio_reset_pin(GPIO_NUM_13);
    if(err!=ESP_OK)return err;
    gpio_config_t cfg{};
    cfg.pin_bit_mask=1ULL<<GPIO_NUM_13;
    cfg.mode=GPIO_MODE_INPUT;
    cfg.pull_up_en=GPIO_PULLUP_DISABLE; // externally verified 3.3 V idle
    cfg.pull_down_en=GPIO_PULLDOWN_DISABLE;
    cfg.intr_type=GPIO_INTR_DISABLE; // dedicated 10 ms polling supervisor
    const esp_err_t result=gpio_config(&cfg);
    ready=result==ESP_OK;
    if(ready)ESP_LOGI("flow_gpio","GPIO13 digital input initialized; raw=%d",gpio_get_level(GPIO_NUM_13));
    return result;
}
FlowInputState flow_gpio_poll() {
    if(!ready) return {};
    return input.update(gpio_get_level(GPIO_NUM_13)!=0,static_cast<uint64_t>(esp_timer_get_time()/1000));
}
}
