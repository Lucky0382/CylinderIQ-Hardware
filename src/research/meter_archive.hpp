#pragma once
#include "cJSON.h"
#include <cstdint>
namespace ciq {
void meter_archive_init();
void meter_archive_ingest(const char* hex);
cJSON* meter_archive_status();
cJSON* meter_archive_page(const char* boot,uint64_t after,unsigned limit);
cJSON* meter_interval_request(const cJSON* body,int& status);
}
