#pragma once
#include "leak_input.hpp"
#include "esp_err.h"
namespace ciq {
esp_err_t leak_gpio_init();
LeakInputState leak_gpio_poll(uint64_t now);
}
