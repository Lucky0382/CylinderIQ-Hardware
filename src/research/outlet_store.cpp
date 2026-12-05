#include "outlet_store.hpp"
#include "outlet_codec.hpp"
#include "nvs.h"
#include <memory>
#include <new>
namespace ciq {
static constexpr const char* ns="ciq_research",*key="outlet_v1";
esp_err_t outlet_load(OutletLedger& ledger){
    nvs_handle_t h;auto e=nvs_open(ns,NVS_READONLY,&h);if(e!=ESP_OK)return e;
    std::unique_ptr<OutletBytes> bytes(new(std::nothrow) OutletBytes);
    if(!bytes){nvs_close(h);return ESP_ERR_NO_MEM;}
    size_t n=bytes->size();e=nvs_get_blob(h,key,bytes->data(),&n);nvs_close(h);
    if(e!=ESP_OK)return e;
    return decode_outlets(bytes->data(),n,ledger)?ESP_OK:ESP_ERR_INVALID_CRC;
}
esp_err_t outlet_save(const OutletLedger& ledger){
    std::unique_ptr<OutletBytes> bytes(new(std::nothrow) OutletBytes);
    if(!bytes)return ESP_ERR_NO_MEM;
    auto n=encode_outlets(ledger,*bytes);nvs_handle_t h;
    auto e=nvs_open(ns,NVS_READWRITE,&h);if(e!=ESP_OK)return e;
    e=nvs_set_blob(h,key,bytes->data(),n);
    if(e==ESP_OK)e=nvs_commit(h);
    nvs_close(h);return e;
}
}
