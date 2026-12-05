#pragma once
#include "esp_err.h"
namespace ciq {
esp_err_t commissioning_init();
bool commissioning_authorized(const char* token);
bool commissioning_is_open();
void commissioning_close();
}
