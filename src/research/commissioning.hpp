#pragma once
#include "esp_err.h"
namespace ciq {
esp_err_t commissioning_init();
bool commissioning_authorized(const char* token);
bool commissioning_is_open();
// Create a short-lived pending capability; not authorized until physical hold.
bool commissioning_request(char (&token)[33]);
void commissioning_close();
}
