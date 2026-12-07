#include "flow_gpio.hpp"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "soc/soc.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"
#include "soc/rtc_io_reg.h"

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
InputRegisterSnapshot input_register_snapshot() {
    InputRegisterSnapshot s{};
    s.gpio13_mux=REG_READ(IO_MUX_GPIO13_REG);
    s.gpio13_rtc=REG_READ(RTC_IO_TOUCH_PAD13_REG);
    s.gpio6_rtc=REG_READ(RTC_IO_TOUCH_PAD6_REG);
    s.digital_input_enabled=(s.gpio13_mux&FUN_IE)!=0;
    s.digital_output_enabled=(REG_READ(GPIO_ENABLE_REG)&(1U<<13))!=0;
    s.rtc_selected=(s.gpio13_rtc&RTC_IO_TOUCH_PAD13_MUX_SEL)!=0;
    s.digital_gpio_function=((s.gpio13_mux&MCU_SEL_M)>>MCU_SEL_S)==PIN_FUNC_GPIO;
    s.gpio13_register_high=(REG_READ(GPIO_IN_REG)&(1U<<13))!=0;
    s.gpio13_api_high=gpio_get_level(GPIO_NUM_13)!=0;
    s.leak_rtc_selected=(s.gpio6_rtc&RTC_IO_TOUCH_PAD6_MUX_SEL)!=0;
    s.leak_pullup_enabled=(s.gpio6_rtc&RTC_IO_TOUCH_PAD6_RUE)!=0;
    return s;
}
FlowInputState flow_gpio_poll() {
    if(!ready) return {};
    // A disabled input buffer reads zero, which must not be accepted as flow.
    const auto hw=input_register_snapshot();
    if(!hw.flow_config_ok()){input=FlowInput{};return {};}
    return input.update(gpio_get_level(GPIO_NUM_13)!=0,static_cast<uint64_t>(esp_timer_get_time()/1000));
}
}
