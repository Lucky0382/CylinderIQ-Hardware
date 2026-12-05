#pragma once
#include "cJSON.h"
#include "clock_alignment.hpp"
#include <cstdint>
namespace ciq {
void clock_archive_init();
// Same S3 boot and exact remote boot/IEEE required. Empty IEEE denotes coordinator.
Alignment clock_align(const char* s3_boot,const char* ieee_wire,uint64_t remote_boot,uint64_t remote_ms);
cJSON* clock_alignment_json(const char* s3_boot,const char* ieee_wire,uint64_t remote_boot,uint64_t remote_ms);
cJSON* clock_archive_page(const char* boot,uint64_t after,unsigned limit);
}
