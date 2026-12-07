#include "leak_gpio.hpp"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_adc/adc_oneshot.h"
namespace ciq {
static constexpr gpio_num_t pin=GPIO_NUM_6;
static adc_oneshot_unit_handle_t unit=nullptr;
static bool ready=false, sampled=false;
static uint64_t last=0;
static LeakInput input;
static LeakInputState state;
esp_err_t leak_gpio_init(){
    ready=false;
    adc_oneshot_unit_init_cfg_t cfg{};
    cfg.unit_id=ADC_UNIT_1;
    auto e=adc_oneshot_new_unit(&cfg,&unit);
    if(e!=ESP_OK)return e;
    adc_oneshot_chan_cfg_t channel{};
    channel.atten=ADC_ATTEN_DB_12;
    channel.bitwidth=ADC_BITWIDTH_12;
    e=adc_oneshot_config_channel(unit,ADC_CHANNEL_5,&channel);
    if(e==ESP_OK)e=rtc_gpio_init(pin);
    if(e==ESP_OK)e=rtc_gpio_set_direction(pin,RTC_GPIO_MODE_INPUT_ONLY);
    if(e==ESP_OK)e=rtc_gpio_pulldown_dis(pin);
    if(e==ESP_OK)e=rtc_gpio_pullup_en(pin);
    if(e!=ESP_OK){adc_oneshot_del_unit(unit);unit=nullptr;return e;}
    ready=true;return ESP_OK;
}
LeakInputState leak_gpio_poll(uint64_t now){
    if(!ready)return {};
    if(sampled&&now>=last&&now-last<100)return state;
    sampled=true;last=now;
    int adc=-1;
    const auto e=adc_oneshot_read(unit,ADC_CHANNEL_5,&adc);
    // Preserve the original RTC-pad pull-up for the resistive rope.
    const auto pull=rtc_gpio_pullup_en(pin);
    state=input.update(e==ESP_OK&&pull==ESP_OK,adc,now);
    return state;
}
}
