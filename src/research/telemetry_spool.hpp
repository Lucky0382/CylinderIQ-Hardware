#pragma once
#include "spool_format.hpp"
#include "cJSON.h"
namespace ciq {
void spool_init(const char* boot_id);
void spool_offer(const SpoolItem& item);
cJSON* spool_status();
cJSON* spool_segment(unsigned slot,int& status);
cJSON* spool_verify_receipt(const cJSON* body,int& status,bool reclaim=false);
cJSON* spool_inventory(unsigned start,unsigned limit);
}
