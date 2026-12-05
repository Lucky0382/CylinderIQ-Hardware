#pragma once
#include "cJSON.h"
#include "tap_event_ledger.hpp"
namespace ciq {
void tap_event_init();
// Latest durable event must be a normal stop; invalidated or cancelled events fail.
bool tap_event_completed(const Ieee& ieee,uint64_t boot,uint64_t id,uint64_t& start,uint64_t& stop);
void tap_event_enqueue(const char* frame);
cJSON* tap_event_status();
cJSON* tap_event_page(const char* id,unsigned after,unsigned limit);
}
