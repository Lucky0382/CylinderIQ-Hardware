#pragma once
#include "flow_input.hpp"
#include "esp_err.h"

namespace ciq {
// Called once from the future research supervisor, then sampled at 10 ms.
// Not enabled by the legacy firmware entry point.
esp_err_t flow_gpio_init();
FlowInputState flow_gpio_poll();
}
