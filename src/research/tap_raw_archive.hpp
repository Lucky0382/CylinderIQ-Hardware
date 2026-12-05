#pragma once
#include "cJSON.h"
#include "../../src_c6/research/tap_raw_wire.hpp"
#include "outlet_thermal.hpp"
#include <cstdint>
namespace ciq {
void tap_raw_archive_init();
void tap_raw_archive_ingest(const char* hex);
cJSON* tap_raw_archive_page(const char* boot,uint64_t after,unsigned limit);
cJSON* tap_raw_archive_status();
struct ThermalScan {
    ArrivalResult arrival{};CoolingResult cooling{};
    uint64_t oldest=0,newest=0,matched=0,latest_leaf_ms=0;
    bool available=false,complete_scan=false;
};
ThermalScan tap_thermal_scan(const Ieee& ieee,const tapiq::SampleRom& rom,uint64_t leaf_boot,
    uint64_t start,uint64_t stop,OutletPath path,double threshold,double ambient);
}
