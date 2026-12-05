#pragma once
#include "sensor_registry.hpp"
#include "esp_err.h"
namespace ciq {
bool sensors_registry_snapshot(SensorRegistry& dst,uint32_t& revision,bool& storage_ok,bool& bus_ok);
// Internal only until authenticated commissioning transport is implemented.
esp_err_t sensors_registry_assign(const Rom& rom,Role role,uint32_t expected_revision,
                                 const char* name,const char* location,bool enabled,
                                 bool logging,double offset,uint32_t interval);
}
