#pragma once
namespace ciq {
bool ota_uart_dispatch(const char* method,const char* path,const char* body,int* status,char** response);
}
