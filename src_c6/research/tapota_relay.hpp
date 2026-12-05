#pragma once
#include "device_inventory.hpp"
#include "tapota_wire.hpp"
namespace ciq {
// Only the wired OTA dispatcher calls this synchronous relay.
// Exact IEEE, request ID, session and operation must match the reply.
bool tapota_exchange(const Ieee& ieee,const tapota::Message& request,tapota::Message& response);
bool tapota_uart_dispatch(const char* method,const char* path,const char* body,int* status,char** response);
}
