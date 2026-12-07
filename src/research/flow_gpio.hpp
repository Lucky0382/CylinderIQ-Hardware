#pragma once
#include "flow_input.hpp"
#include "esp_err.h"

namespace ciq {
// Called once from the future research supervisor, then sampled at 10 ms.
// Not enabled by the legacy firmware entry point.
esp_err_t flow_gpio_init();
FlowInputState flow_gpio_poll();
struct InputRegisterSnapshot {
    uint32_t gpio13_mux,gpio13_rtc,gpio6_rtc;
    bool digital_input_enabled,digital_output_enabled,rtc_selected,digital_gpio_function;
    bool gpio13_register_high,gpio13_api_high,leak_rtc_selected,leak_pullup_enabled;
    bool flow_config_ok() const {
        return digital_input_enabled&&!digital_output_enabled&&!rtc_selected&&digital_gpio_function;
    }
};
// Read only: no reconfiguration, safe from HTTP or calculation task.
InputRegisterSnapshot input_register_snapshot();
}
