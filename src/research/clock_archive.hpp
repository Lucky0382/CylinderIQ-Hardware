#pragma once
#include "cJSON.h"
#include <cstdint>
namespace ciq {
void clock_archive_init();
cJSON* clock_archive_page(const char* boot,uint64_t after,unsigned limit);
}
