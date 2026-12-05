// Research Edition: single OneWire owner, explicit ROM commissioning.
// Existing low-level bit-bang and Search ROM primitives retained.
#include "sensors.h"
#include "nvs_store.h"
#include "research/sensor_runtime.hpp"
#include "research/raw_archive.hpp"
#include "research/registry_store.hpp"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <cstdio>

static const char* TAG="sensors";
static gpio_num_t s_sensors_gpio=GPIO_NUM_7;
static SemaphoreHandle_t s_mutex=nullptr;
static ciq::SensorRegistry s_registry;
static uint32_t s_revision=0;
static bool s_storage_ok=false,s_from_nvs=false,s_bus_ok=false;
static int s_bus_count=0;
static std::atomic<bool> s_rescan_requested{true};
static constexpr uint64_t required_max_age_ms=3000;
static constexpr ciq::Role legacy_roles[]={ciq::Role::hot_outlet,ciq::Role::cylinder_inlet,
    ciq::Role::mains_supply,ciq::Role::tundish};
static uint64_t now_ms(){return static_cast<uint64_t>(esp_timer_get_time()/1000);}
bool sensors_gpio_allowed(int pin) {
    switch(pin){case 1:case 2:case 3:case 7:case 8:case 9:case 10:case 11:case 12:case 14:return true;default:return false;}
}

static portMUX_TYPE s_ow_mux = portMUX_INITIALIZER_UNLOCKED;

static inline void ow_release(void)
{
    gpio_set_level(s_sensors_gpio, 1);
}

static inline void ow_drive_low(void)
{
    gpio_set_level(s_sensors_gpio, 0);
}

static void configure_ow_pin(gpio_num_t pin)
{
    gpio_config_t ow_cfg = {
        .pin_bit_mask = (1ULL << pin),
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,         // internal pullup enabled
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&ow_cfg);
    s_sensors_gpio = pin;
    ow_release();
    ets_delay_us(100);
}

// Reset pulse. Returns true if at least one device pulls the presence pulse.
static bool ow_reset(void)
{
    ow_release();
    ets_delay_us(10);
    if (gpio_get_level(s_sensors_gpio) == 0) {
        ESP_LOGW(TAG, "OneWire pin %d stuck LOW before reset — check pullup or short to GND", (int)s_sensors_gpio);
        return false;
    }

    ow_drive_low();
    ets_delay_us(480);
    ow_release();
    ets_delay_us(70);
    bool presence = (gpio_get_level(s_sensors_gpio) == 0);
    ets_delay_us(410);

    if (gpio_get_level(s_sensors_gpio) == 0) {
        ESP_LOGW(TAG, "OneWire pin %d stuck LOW after reset — held down", (int)s_sensors_gpio);
        return false;
    }

    return presence;
}

// Write a single bit. Critical section keeps timing deterministic.
static void ow_write_bit(uint8_t bit)
{
    portENTER_CRITICAL(&s_ow_mux);
    ow_drive_low();
    if (bit) {
        ets_delay_us(5);
        ow_release();
        ets_delay_us(55);
    } else {
        ets_delay_us(60);
        ow_release();
        ets_delay_us(5);
    }
    portEXIT_CRITICAL(&s_ow_mux);
}

// Read a single bit.
static uint8_t ow_read_bit(void)
{
    portENTER_CRITICAL(&s_ow_mux);
    ow_drive_low();
    ets_delay_us(3);
    ow_release();
    ets_delay_us(10);
    uint8_t bit = (uint8_t)gpio_get_level(s_sensors_gpio);
    ets_delay_us(47);
    portEXIT_CRITICAL(&s_ow_mux);
    return bit;
}

static void ow_write_byte(uint8_t byte)
{
    for (int i = 0; i < 8; i++) {
        ow_write_bit(byte & 0x01);
        byte >>= 1;
    }
}

static uint8_t ow_read_byte(void)
{
    uint8_t byte = 0;
    for (int i = 0; i < 8; i++) {
        byte |= (ow_read_bit() << i);
    }
    return byte;
}

// ──────────────────────────────────────────────────────────────
// DS18B20 protocol
// ──────────────────────────────────────────────────────────────

#define CMD_SEARCH_ROM      0xF0
#define CMD_SKIP_ROM        0xCC
#define CMD_MATCH_ROM       0x55
#define CMD_CONVERT_T       0x44
#define CMD_READ_SCRATCHPAD 0xBE

// CRC-8 Dallas/Maxim
static uint8_t ds18b20_crc8(const uint8_t *data, uint8_t len)
{
    uint8_t crc = 0;
    for (uint8_t i = 0; i < len; i++) {
        uint8_t byte = data[i];
        for (uint8_t b = 0; b < 8; b++) {
            uint8_t mix = (crc ^ byte) & 0x01;
            crc >>= 1;
            if (mix) crc ^= 0x8C;
            byte >>= 1;
        }
    }
    return crc;
}

// Format ROM address as hex string for logging. Uses rotating buffers to allow multiple calls in one log.
static const char *rom_to_str(const uint8_t *rom)
{
    static char bufs[4][20];
    static int idx = 0;
    char *buf = bufs[idx++ % 4];
    snprintf(buf, 20, "%02X%02X%02X%02X%02X%02X%02X%02X",
             rom[0], rom[1], rom[2], rom[3], rom[4], rom[5], rom[6], rom[7]);
    return buf;
}

// ──────────────────────────────────────────────────────────────
// OneWire Search ROM — discovers all devices on the bus
//
// Standard 1-Wire Search algorithm. Each call to ow_search_next()
// discovers one device. Call ow_search_first() to reset, then
// ow_search_next() repeatedly until it returns false.
// ──────────────────────────────────────────────────────────────

static uint8_t s_search_rom[8];
static int     s_search_last_discrepancy;
static bool    s_search_last_device;

static bool ow_search_next(uint8_t *rom_out)
{
    if (s_search_last_device) return false;
    if (!ow_reset()) return false;

    ow_write_byte(CMD_SEARCH_ROM);

    int last_zero = -1;

    for (int bit_pos = 0; bit_pos < 64; bit_pos++) {
        int byte_idx = bit_pos / 8;
        int bit_mask = 1 << (bit_pos % 8);

        // Read bit and its complement from the bus
        uint8_t id_bit  = ow_read_bit();
        uint8_t cmp_bit = ow_read_bit();

        if (id_bit == 1 && cmp_bit == 1) {
            // No devices responding — bus error
            return false;
        }

        uint8_t direction;
        if (id_bit != cmp_bit) {
            // All remaining devices agree on this bit
            direction = id_bit;
        } else {
            // Discrepancy — multiple devices differ at this bit position
            if (bit_pos == s_search_last_discrepancy) {
                direction = 1;  // Take the 1-branch this time
            } else if (bit_pos > s_search_last_discrepancy) {
                direction = 0;  // New territory — take 0-branch first
            } else {
                // Repeat the direction from the previous search
                direction = (s_search_rom[byte_idx] & bit_mask) ? 1 : 0;
            }
            if (direction == 0) {
                last_zero = bit_pos;
            }
        }

        // Record the chosen bit
        if (direction) {
            s_search_rom[byte_idx] |= (uint8_t)bit_mask;
        } else {
            s_search_rom[byte_idx] &= (uint8_t)~bit_mask;
        }

        // Send the chosen direction to select matching devices
        ow_write_bit(direction);
    }

    s_search_last_discrepancy = last_zero;
    if (last_zero == -1) {
        s_search_last_device = true;
    }

    memcpy(rom_out, s_search_rom, 8);

    // Validate CRC (byte[7] is the CRC of bytes[0..6])
    if (ds18b20_crc8(rom_out, 7) != rom_out[7]) {
        ESP_LOGW(TAG, "Search ROM CRC mismatch: %s", rom_to_str(rom_out));
        return false;
    }

    // Verify DS18B20 family code
    if (rom_out[0] != 0x28) {
        ESP_LOGW(TAG, "Non-DS18B20 device found: family=0x%02X", rom_out[0]);
        return false;
    }

    return true;
}

static bool ow_search_first(uint8_t *rom_out)
{
    s_search_last_discrepancy = -1;
    s_search_last_device = false;
    memset(s_search_rom, 0, 8);
    return ow_search_next(rom_out);
}

// ──────────────────────────────────────────────────────────────
// DS18B20 temperature reading
// ──────────────────────────────────────────────────────────────

// Issue Convert T to ALL sensors simultaneously (Skip ROM broadcast).
static bool ds18b20_start_all_conversions(void)
{
    if (!ow_reset()) {
        ESP_LOGW(TAG, "No presence pulse during broadcast convert");
        return false;
    }
    ow_write_byte(CMD_SKIP_ROM);
    ow_write_byte(CMD_CONVERT_T);
    ow_release();  // Pull bus high for parasitic power
    return true;
}

// Read scratchpad from one sensor addressed by its ROM.
static bool ds18b20_read_temp(const uint8_t *rom, float *temp_c, bool *crc_ok)
{
    *crc_ok = true;
    if (!ow_reset()) return false;

    ow_write_byte(CMD_MATCH_ROM);
    for (int i = 0; i < 8; i++) {
        ow_write_byte(rom[i]);
    }

    ow_write_byte(CMD_READ_SCRATCHPAD);
    uint8_t sp[9];
    for (int i = 0; i < 9; i++) {
        sp[i] = ow_read_byte();
    }

    if (ds18b20_crc8(sp, 8) != sp[8]) {
        *crc_ok = false;
        return false;
    }

    // Check for power-on-reset value (0x0550 = 85.0°C) or all-zeros
    int16_t raw = (int16_t)((sp[1] << 8) | sp[0]);
    if (raw == 0x0550 || (sp[0] == 0 && sp[1] == 0 && sp[2] == 0 && sp[3] == 0)) {
        // Sensor hasn't completed a real conversion yet — skip
        return false;
    }

    *temp_c = raw * 0.0625f;
    return true;
}



// A partial, corrupt or overflowing scan is not a new authoritative registry.
static bool scan_bus() {
    ciq::Rom ids[ciq::registry_capacity]{};
    size_t count=0;
    uint8_t raw[8];
    bool found=ow_search_first(raw);
    while(found && count<ciq::registry_capacity) {
        std::memcpy(ids[count++].data(),raw,8);
        if(s_search_last_device)break;
        found=ow_search_next(raw);
    }
    const bool complete=found && s_search_last_device;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    s_bus_ok=complete && s_registry.discover(ids,count);
    s_bus_count=s_bus_ok?static_cast<int>(count):0;
    if(!s_bus_ok)s_registry.invalidate_all();
    const bool ok=s_bus_ok;
    xSemaphoreGive(s_mutex);
    if(!ok)ESP_LOGW(TAG,"Bus scan incomplete/unavailable; retained assignments");
    return ok;
}

void sensors_init(void) {
    s_mutex=xSemaphoreCreateMutex();configASSERT(s_mutex);
    const auto result=ciq::registry_load(s_registry,s_revision);
    s_storage_ok=result==ESP_OK||result==ESP_ERR_NVS_NOT_FOUND;
    s_from_nvs=result==ESP_OK;
    if(!s_storage_ok)ESP_LOGE(TAG,"Registry restore failed: %s; commissioning writes locked",esp_err_to_name(result));
    int pin=nvs_get_ow_gpio();
    if(!sensors_gpio_allowed(pin))pin=7;
    configure_ow_pin(static_cast<gpio_num_t>(pin));
    // No auto-probing of other GPIOs, no import of temperature-ranked roles,
    // and no leak ADC initialization during this research installation.
}

void sensors_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(500));
    uint64_t last_scan=0;
    for(;;) {
        const uint64_t cycle=now_ms();
        if(s_rescan_requested.exchange(false)||cycle-last_scan>=30000) {
            scan_bus();last_scan=now_ms();
        }
        xSemaphoreTake(s_mutex,portMAX_DELAY);
        bool ready=s_bus_ok;
        const uint32_t cycle_revision=s_revision;
        ciq::Rom due[ciq::registry_capacity]{};
        ciq::RawSample raw[ciq::registry_capacity]{};
        bool log_raw[ciq::registry_capacity]{};
        size_t count=0;
        for(size_t i=0;i<s_registry.count();++i) {
            const auto& s=*s_registry.at(i);
            const bool required=s.role==ciq::Role::hot_outlet||s.role==ciq::Role::cylinder_inlet||
                s.role==ciq::Role::mains_supply;
            // Required channels are read together every conversion; otherwise
            // different intervals can starve the coherent thermal model.
            if(s.present&&s.enabled&&(required||!s.has_sample||now_ms()-s.sample_ms>=s.interval_ms))
            {
                due[count]=s.rom;
                auto& r=raw[count];std::memcpy(r.rom,s.rom.data(),8);
                r.sensor_revision=cycle_revision;r.role=static_cast<uint8_t>(s.role);
                r.offset_c=static_cast<float>(s.offset_c);r.interval_ms=s.interval_ms;
                log_raw[count]=s.logging;++count;
            }
        }
        xSemaphoreGive(s_mutex);
        if(!ready||!count) {
            if(!ready)s_rescan_requested.store(true);
            vTaskDelay(pdMS_TO_TICKS(ready?100:1000));continue;
        }
        if(!ds18b20_start_all_conversions()) {
            xSemaphoreTake(s_mutex,portMAX_DELAY);
            s_registry.invalidate_all();s_bus_ok=false;
            const bool changed=cycle_revision!=s_revision;
            xSemaphoreGive(s_mutex);
            size_t logged=0;
            const auto failed_at=now_ms();
            for(size_t i=0;i<count;++i)if(log_raw[i]) {
                auto r=ciq::finish_raw(raw[i],0,failed_at,false,false,true,NAN);
                if(changed)r.flags|=ciq::configuration_changed;
                raw[logged++]=r;
            }
            ciq::raw_archive_append(raw,logged);
            s_rescan_requested.store(true);vTaskDelay(pdMS_TO_TICKS(1000));continue;
        }
        // Externally powered DS18B20s, 12-bit conversion. One bus master only.
        vTaskDelay(pdMS_TO_TICKS(760)+1);
        const uint64_t converted=now_ms();
        float temperatures[ciq::registry_capacity];
        bool checks[ciq::registry_capacity];
        for(size_t i=0;i<count;++i) {
            float temp=NAN; bool crc_ok=true;
            const bool ok=ds18b20_read_temp(due[i].data(),&temp,&crc_ok);
            temperatures[i]=ok?temp:NAN;checks[i]=crc_ok;
            raw[i]=ciq::finish_raw(raw[i],converted,now_ms(),true,ok,crc_ok,temp);
        }
        // Publish the entire conversion together, never partially updated role values.
        xSemaphoreTake(s_mutex,portMAX_DELAY);
        const bool changed=cycle_revision!=s_revision;
        for(size_t i=0;i<count;++i) {
            if(changed)raw[i].flags|=ciq::configuration_changed;
            else if(!s_registry.record(due[i],temperatures[i],converted,checks[i]))
                raw[i].flags|=ciq::registry_rejected;
        }
        xSemaphoreGive(s_mutex);
        size_t logged=0;
        for(size_t i=0;i<count;++i)if(log_raw[i])raw[logged++]=raw[i];
        ciq::raw_archive_append(raw,logged);
        const uint64_t elapsed=now_ms()-cycle;
        if(elapsed<1000)vTaskDelay(pdMS_TO_TICKS(1000-elapsed)+1);
        else vTaskDelay(1);
    }
}

static float role_value(ciq::Role role,uint64_t now) {
    const auto* s=s_registry.assigned(role);
    if(!s_storage_ok||!s_bus_ok||!s||ciq::SensorRegistry::quality(*s,now,required_max_age_ms)!=ciq::Quality::valid)return NAN;
    return static_cast<float>(s->raw_c+s->offset_c);
}
sensor_readings_t sensors_get(void) {
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    const auto now=now_ms();
    sensor_readings_t r{};
    r.hot_outlet=role_value(ciq::Role::hot_outlet,now);
    r.cylinder_inlet=role_value(ciq::Role::cylinder_inlet,now);
    r.mains_supply=role_value(ciq::Role::mains_supply,now);
    r.tundish=role_value(ciq::Role::tundish,now);
    r.valid=std::isfinite(r.hot_outlet)&&std::isfinite(r.cylinder_inlet)&&std::isfinite(r.mains_supply);
    r.config_revision=s_revision;
    if(r.valid) {
        const auto a=s_registry.assigned(ciq::Role::hot_outlet)->sample_ms;
        const auto b=s_registry.assigned(ciq::Role::cylinder_inlet)->sample_ms;
        const auto c=s_registry.assigned(ciq::Role::mains_supply)->sample_ms;
        r.sample_ms=std::min(a,std::min(b,c));
        // Require all three channels to originate from the same conversion.
        r.valid=a==b&&b==c;
    }
    if(std::isfinite(r.tundish))r.tundish_sample_ms=s_registry.assigned(ciq::Role::tundish)->sample_ms;
    r.leak_wet=false; // Not installed, not a verified dry measurement.
    xSemaphoreGive(s_mutex);return r;
}
sensor_map_t sensors_get_map(void) {
    sensor_map_t m{};
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    m.mapped=true;m.from_nvs=s_from_nvs;m.bus_count=s_bus_count;
    m.active_gpio=static_cast<int>(s_sensors_gpio);m.leak_gpio=-1;
    const auto now=now_ms();
    for(int i=0;i<SENSOR_COUNT;++i) {
        const auto* s=s_registry.assigned(legacy_roles[i]);
        if(s)std::memcpy(m.roms[i],s->rom.data(),8);
        else {std::memset(m.roms[i],0xff,8);if(i<3)m.mapped=false;}
        m.temps[i]=role_value(legacy_roles[i],now);
        m.present[i]=std::isfinite(m.temps[i]);
    }
    xSemaphoreGive(s_mutex);return m;
}
int sensors_get_gpio(void){return static_cast<int>(s_sensors_gpio);}
void sensors_set_gpio(int pin) {
    // Do not reconfigure a live bus from an HTTP handler. Explicit boot
    // configuration/migration will be provided through authenticated setup.
    if(pin!=sensors_get_gpio())ESP_LOGW(TAG,"Live OneWire GPIO change refused");
}
void sensors_rescan(void){s_rescan_requested.store(true);}
bool sensors_swap_roles(int,int){return false;} // legacy unauthenticated mutation disabled

namespace ciq {
bool sensors_registry_snapshot(SensorRegistry& dst,uint32_t& revision,bool& storage_ok,bool& bus_ok) {
    if(!s_mutex)return false;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    dst=s_registry;revision=s_revision;storage_ok=s_storage_ok;bus_ok=s_bus_ok;
    xSemaphoreGive(s_mutex);return true;
}
esp_err_t sensors_registry_assign(const Rom& rom,Role role,uint32_t expected_revision,
                                 const char* name,const char* location,bool enabled,
                                 bool logging,double offset,uint32_t interval) {
    if(!s_mutex)return ESP_ERR_INVALID_STATE;
    std::unique_ptr<SensorRegistry> next(new(std::nothrow) SensorRegistry);
    if(!next)return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    esp_err_t err=ESP_ERR_INVALID_STATE;
    const bool required=role==Role::hot_outlet||role==Role::cylinder_inlet||role==Role::mains_supply;
    if(required&&enabled&&interval!=1000) {
        xSemaphoreGive(s_mutex);return ESP_ERR_INVALID_ARG;
    }
    if(s_storage_ok&&expected_revision==s_revision&&s_revision!=UINT32_MAX) {
        *next=s_registry;
        if(next->assign(rom,role)&&next->label(rom,name,location)&&
           next->configure(rom,enabled,logging,std::round(offset*1000.0)/1000.0,interval)) {
            next->invalidate_all(); // no prior sample attributed to a new role
            err=registry_save(*next,s_revision+1);
            if(err==ESP_OK){s_registry=*next;++s_revision;s_from_nvs=true;}
        } else err=ESP_ERR_INVALID_ARG;
    }
    xSemaphoreGive(s_mutex);return err;
}
}
