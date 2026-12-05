#pragma once
#include "sensor_registry.hpp"
#include "esp_err.h"
namespace ciq {
// Caller serializes operations. ESP_ERR_NVS_NOT_FOUND = first commissioning;
// any other error requires explicit recovery, never auto-erase.
esp_err_t registry_load(SensorRegistry& reg,uint32_t& revision);
esp_err_t registry_save(const SensorRegistry& reg,uint32_t revision);
}
