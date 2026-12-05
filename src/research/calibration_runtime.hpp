#pragma once
#include "cJSON.h"
namespace ciq {
void calibration_init();
// Caller authenticates physical commissioning session. API is research-only.
cJSON* calibration_request(const cJSON* body,bool truth,int& status);
cJSON* calibration_page(unsigned after,unsigned limit);
cJSON* recovery_request(const cJSON* body,int& status);
cJSON* fusion_request(const cJSON* body,int& status);
cJSON* energy_request(const cJSON* body,int& status);
cJSON* budget_request(const cJSON* body,int& status);
}
