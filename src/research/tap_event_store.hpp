#pragma once
#include "cJSON.h"
namespace ciq {
void tap_event_init();
void tap_event_enqueue(const char* frame);
cJSON* tap_event_status();
cJSON* tap_event_page(const char* id,unsigned after,unsigned limit);
}
