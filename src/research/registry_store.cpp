#include "registry_store.hpp"
#include "registry_codec.hpp"
#include "nvs.h"
#include <memory>
#include <new>
namespace ciq {
static constexpr const char* ns="ciq_research",*key="registry_v1";
esp_err_t registry_load(SensorRegistry& reg,uint32_t& revision) {
    nvs_handle_t h;
    auto e=nvs_open(ns,NVS_READONLY,&h);if(e!=ESP_OK)return e;
    std::unique_ptr<ConfigBytes> data(new(std::nothrow) ConfigBytes);
    if(!data){nvs_close(h);return ESP_ERR_NO_MEM;}
    size_t n=data->size();
    e=nvs_get_blob(h,key,data->data(),&n);nvs_close(h);
    if(e!=ESP_OK)return e;
    return decode_config(data->data(),n,reg,revision)?ESP_OK:ESP_ERR_INVALID_CRC;
}
esp_err_t registry_save(const SensorRegistry& reg,uint32_t revision) {
    std::unique_ptr<ConfigBytes> data(new(std::nothrow) ConfigBytes);
    if(!data)return ESP_ERR_NO_MEM;
    const auto n=encode_config(reg,revision,*data);
    nvs_handle_t h;
    auto e=nvs_open(ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    e=nvs_set_blob(h,key,data->data(),n);
    if(e==ESP_OK)e=nvs_commit(h);
    nvs_close(h);return e;
}
}
