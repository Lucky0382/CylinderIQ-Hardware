#include "flow_gpio.hpp"
#include "driver/gpio.h"
#include "esp_timer.h"

namespace ciq {
static FlowInput input;
static bool ready=false;
esp_err_t flow_gpio_init() {
    gpio_config_t cfg{};
    cfg.pin_bit_mask=1ULL<<GPIO_NUM_13;
    cfg.mode=GPIO_MODE_INPUT;
    cfg.pull_up_en=GPIO_PULLUP_DISABLE; // external 10k pull-up fitted
    cfg.pull_down_en=GPIO_PULLDOWN_DISABLE;
    cfg.intr_type=GPIO_INTR_DISABLE; // dedicated 10 ms polling supervisor
    const esp_err_t result=gpio_config(&cfg);
    ready=result==ESP_OK;
    input=FlowInput{};
    return result;
}
FlowInputState flow_gpio_poll() {
    if(!ready) return {};
    return input.update(gpio_get_level(GPIO_NUM_13)!=0,static_cast<uint64_t>(esp_timer_get_time()/1000));
}
}
