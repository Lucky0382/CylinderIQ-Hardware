#pragma once
#include "esp_http_server.h"
namespace ciq {
esp_err_t ota_service_init();
esp_err_t ota_status_handler(httpd_req_t*);
esp_err_t ota_upload_handler(httpd_req_t*);
esp_err_t ota_activate_handler(httpd_req_t*);
esp_err_t ota_confirm_handler(httpd_req_t*);
esp_err_t ota_discard_handler(httpd_req_t*);
esp_err_t ota_c6_status_handler(httpd_req_t*);
esp_err_t ota_c6_upload_handler(httpd_req_t*);
esp_err_t ota_c6_activate_handler(httpd_req_t*);
esp_err_t ota_c6_confirm_handler(httpd_req_t*);
esp_err_t ota_c6_discard_handler(httpd_req_t*);
esp_err_t ota_tap_frame_handler(httpd_req_t*);
}
