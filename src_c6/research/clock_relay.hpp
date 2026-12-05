#pragma once
#include "clock_wire.hpp"
#include "device_inventory.hpp"
namespace ciq {
bool tap_clock_exchange(unsigned index,Ieee& ieee,iqclock::Response& response);
}
