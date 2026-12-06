#pragma once
#include "cJSON.h"
#include "esp_http_server.h"
namespace ciq {
void spool_auth_init();
bool spool_auto_enabled();
cJSON* spool_auth_status();
cJSON* spool_auth_configure(const cJSON* body,int& status);
esp_err_t spool_auto_handler(httpd_req_t* req);
}
