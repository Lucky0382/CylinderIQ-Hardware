// CylinderIQ Hub V2 — main_s3.cpp (ESP32-S3 Application Processor)
//
// Boot sequence:
//   1. NVS init
//   2. Sensor GPIO init
//   3. UART1 bridge init (to C6)
//   4. Start sensor_task        (core 0, priority 5)
//   5. Start calc_task          (core 0, priority 4)
//   6. Start uart_bridge_rx_task (core 1, priority 6)
//   7. Start uart_bridge_push_task (core 1, priority 3)
//
// S3 serves Wi-Fi HTTP and BLE for the PoE tablet; C6 may be absent during bench commissioning.

#include "api_handlers.h"
#include "ble_server.h"
#include "calculations.h"
#include "http_server.h"
#include "nvs_store.h"
#include "sensors.h"
#include "uart_bridge.h"
#include "wifi_ap.h"
#include "buttons.h"
#include "research/archive_runtime.hpp"
#include "research/raw_archive.hpp"
#include "research/commissioning.hpp"
#include "research/ota_core.hpp"
#include "research/ota_service.hpp"
#include "research/diagnostics.hpp"
#include "research/tap_event_store.hpp"
#include "research/calibration_runtime.hpp"
#include "research/clock_archive.hpp"
#include "research/tap_raw_archive.hpp"
#include "research/meter_archive.hpp"
#include "research/telemetry_spool.hpp"
#include "research/spool_auth.hpp"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "cJSON.h"
#include <cstdlib>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main_s3";
// Install once, before starting any JSON producer. ESP-IDF free() accepts
// heap_caps_malloc pointers. JSON buffers are task-context data, not DMA.
static void* research_json_alloc(size_t n){
    return heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
}
static void configure_json_heap(){
    if(heap_caps_get_total_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>0){
        cJSON_Hooks hooks{};hooks.malloc_fn=research_json_alloc;hooks.free_fn=std::free;
        cJSON_InitHooks(&hooks);
        ESP_LOGI(TAG,"JSON allocations assigned to PSRAM; BLE retained");
    }else ESP_LOGW(TAG,"No PSRAM; JSON retains default allocator");
}
static void memory_checkpoint(const char* stage){
    constexpr uint32_t caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    ESP_LOGI(TAG,"HEAP %s internal_free=%u internal_largest=%u psram_free=%u",stage,
        unsigned(heap_caps_get_free_size(caps)),unsigned(heap_caps_get_largest_free_block(caps)),
        unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)));
}

// ──────────────────────────────────────────────────────────────
// BLE push task — sends sensor JSON to connected BLE client every 5s.
// Calls api_dispatch("GET", "/sensors") to get the exact same JSON
// the REST endpoint returns, then hands it to ble_server_notify_sensors().
// Core 1, priority 2 (lowest — UART tasks take priority).
// ──────────────────────────────────────────────────────────────
static void ble_push_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "BLE push task started");
    for (;;) {
        calc_result_t cr = calc_get();
        int interval_ms = (cr.flow_active || cr.tundish_alert || cr.leak_alert) ? 1000 : 5000;
        vTaskDelay(pdMS_TO_TICKS(interval_ms));
        char *body  = NULL;
        int   status = 200;
        api_dispatch("GET", "/sensors", "", &body, &status);
        if (body && status == 200) {
            ble_server_notify_sensors(body);
        }
        if (body) free(body);
    }
}

// ──────────────────────────────────────────────────────────────
// Calculation task — runs calc_run() after every sensor cycle.
// Sensor task takes ~810 ms per cycle; we poll every 1 s to
// ensure we always have a fresh result ready for UART dispatch.
// ──────────────────────────────────────────────────────────────
static void calc_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Calc task started");
    for (;;) {
        calc_run();
        vTaskDelay(pdMS_TO_TICKS(10) > 0 ? pdMS_TO_TICKS(10) : 1);
    }
}

// ──────────────────────────────────────────────────────────────
// app_main
// ──────────────────────────────────────────────────────────────
extern "C" void app_main(void)
{
    configure_json_heap();
    iqota::start_trial_guard();
    ESP_LOGI(TAG, "CylinderIQ Hub V2 — S3 booting");

    // ── 1. NVS ───────────────────────────────────────────────
    nvs_store_init();
    ciqdiag::init();

    // Log key config so first-boot state is visible in serial monitor
    ESP_LOGI(TAG, "tank_size=%d L  heat_type=%d  imm_kw=%.1f x%d",
             (int)nvs_get_tank_size(),
             (int)nvs_get_heat_type(),
             nvs_get_imm_kw(),
             (int)nvs_get_imm_count());
    ESP_LOGI(TAG, "bl_cold=%.2f  bl_hot=%.2f  wiz_complete=%d",
             nvs_get_bl_cold(),
             nvs_get_bl_hot(),
             (int)nvs_get_wiz_complete());

    // ── 2. Sensors ───────────────────────────────────────────
    sensors_init();
    calc_init();

    // ── 3. UART bridge ───────────────────────────────────────
    uart_bridge_init();

    // ── 4. WiFi SoftAP ───────────────────────────────────────
    wifi_ap_init();
    memory_checkpoint("wifi");
    const auto ota_err=ciq::ota_service_init();
    if(ota_err!=ESP_OK)ESP_LOGE(TAG,"OTA disabled: %s",esp_err_to_name(ota_err));

    // ── 5. HTTP server ───────────────────────────────────────
    // HTTP starts after archive initialization below.

    // ── 6. BLE server ────────────────────────────────────────
    // NimBLE host task is started internally by ble_server_init().
    ble_server_init();
    memory_checkpoint("ble");

    ciq::tap_event_init(); // allocate persistent event index before raw archives
    memory_checkpoint("event");
    ciq::calibration_init();
    memory_checkpoint("calibration");
    ciq::archive_init(); // PSRAM allocation after WiFi/BLE initialization
    memory_checkpoint("model");
    ciq::raw_archive_init();
    memory_checkpoint("raw");
    ciq::tap_raw_archive_init();
    memory_checkpoint("tap_raw");
    ciq::meter_archive_init();
    memory_checkpoint("meter");
    ciq::spool_init(ciq::archive_info().boot_id);
    memory_checkpoint("spool");
    ciq::spool_auth_init();
    // Start the response receiver before exposing any commissioning requests.
    const auto rx_ready=xTaskCreatePinnedToCore(uart_bridge_rx_task,"uart_rx",8192,nullptr,6,nullptr,1);
    if(rx_ready!=pdPASS){ESP_LOGE(TAG,"UART RX task allocation failed; startup incomplete");memory_checkpoint("uart_rx_failed");return;}
    memory_checkpoint("uart_rx");
    ciq::clock_archive_init();
    memory_checkpoint("clock");
    const auto commission_err=ciq::commissioning_init();
    if(commission_err!=ESP_OK)ESP_LOGE(TAG,"Commissioning disabled: %s",esp_err_to_name(commission_err));
    memory_checkpoint("before_http");
    if(http_server_start()!=ESP_OK){ESP_LOGE(TAG,"Startup incomplete: HTTP unavailable");memory_checkpoint("http_failed");return;}
    memory_checkpoint("http");

    // ── 7. Hardware Commissioning Buttons ─────────────────────
    // Legacy pairing/toggle buttons not started in monitoring-only research build.

    // ── 5-9. FreeRTOS tasks ──────────────────────────────────
    // sensor_task: one-wire is slow (750 ms/cycle), pin to core 0
    const auto sensors_started=xTaskCreatePinnedToCore(
        sensors_task, "sensors",
        12288, NULL, 5,
        NULL, 0);

    // calc_task: lightweight math, core 0 alongside sensor_task
    const auto calc_started=xTaskCreatePinnedToCore(
        calc_task, "calc",
        4096, NULL, 4,
        NULL, 0);

    // uart_bridge_push_task: low priority periodic push to C6
    const auto uart_push_started=xTaskCreatePinnedToCore(
        uart_bridge_push_task, "uart_push",
        4096, NULL, 3,
        NULL, 1);

    // ble_push_task: lowest priority — pushes /sensors JSON over BLE every 5s
    const auto ble_push_started=xTaskCreatePinnedToCore(
        ble_push_task, "ble_push",
        4096, NULL, 2,
        NULL, 1);

    memory_checkpoint("tasks");
    if(sensors_started!=pdPASS||calc_started!=pdPASS||uart_push_started!=pdPASS||ble_push_started!=pdPASS){
        ESP_LOGE(TAG,"Startup incomplete: task allocation sensors=%d calc=%d uart_push=%d ble_push=%d",int(sensors_started),int(calc_started),int(uart_push_started),int(ble_push_started));
    }else ESP_LOGI(TAG, "All tasks started — S3 running");
    // app_main returns; scheduler takes over
}
