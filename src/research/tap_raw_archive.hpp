#pragma once
#include "cJSON.h"
#include <cstdint>
namespace ciq {
void tap_raw_archive_init();
void tap_raw_archive_ingest(const char* hex);
cJSON* tap_raw_archive_page(const char* boot,uint64_t after,unsigned limit);
cJSON* tap_raw_archive_status();
}
