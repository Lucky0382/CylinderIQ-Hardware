#pragma once
#include "tapiq_rx.hpp"
#include "device_inventory.hpp"
namespace ciq {
struct TapDeviceSnapshot {
    Ieee ieee{};
    bool address_known=false,model_verified=false;
    uint64_t now_ms=0;
    TapSnapshot data{};
};
// Bench-only discovery snapshot. Does not authorize heating or acknowledge events.
uint32_t tap_raw_queue_drops();
bool tap_event_acknowledge(const char* frame);
bool tap_device_snapshot(unsigned index,TapDeviceSnapshot& out,unsigned& total);
}
