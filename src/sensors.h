#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Research Edition: ROM registry owns assignments; no automatic role sorting.

#define DEFAULT_SENSORS_GPIO    GPIO_NUM_7   // Default to GPIO 7 per hardware wiring
#define DEFAULT_LEAK_GPIO       GPIO_NUM_6   // Default leak rope to GPIO 6

#define SENSOR_COUNT        4
#define MAX_BUS_SENSORS     32

#define SENSOR_IDX_HOT_OUTLET       0
#define SENSOR_IDX_CYLINDER_INLET   1
#define SENSOR_IDX_MAINS_SUPPLY     2
#define SENSOR_IDX_TUNDISH          3

typedef struct {
    float hot_outlet;       // degrees C
    float cylinder_inlet;   // degrees C
    float mains_supply;     // degrees C
    float tundish;          // degrees C — PRV discharge pipe temperature
    bool  leak_wet;         // true = leak detected (rope conducting)
    uint64_t sample_ms; // oldest required channel in coherent conversion
    uint64_t tundish_sample_ms;
    uint32_t config_revision;
    bool  valid;            // all three required role samples currently fresh
} sensor_readings_t;

// Auto-discovery mapping status (returned by sensors_get_map)
typedef struct {
    bool    mapped;                             // true if three required roles assigned
    int     bus_count;                          // sensors discovered on bus
    bool    from_nvs;                           // mapping was loaded from NVS
    int     active_gpio;                        // GPIO pin used for OneWire bus
    int     leak_gpio;                          // -1 when not installed
    uint8_t roms[SENSOR_COUNT][8];              // ROM per role (indexed by SENSOR_IDX_*)
    float   temps[SENSOR_COUNT];                // last temperature per role
    bool    present[SENSOR_COUNT];              // sensor responding on bus
} sensor_map_t;

// Initialise GPIO and OneWire. Call before sensors_task().
void sensors_init(void);

// FreeRTOS task entry point. Pass as pvTaskCode to xTaskCreate().
void sensors_task(void *arg);

// Thread-safe snapshot of the latest sensor readings.
sensor_readings_t sensors_get(void);

// Thread-safe snapshot of the current sensor mapping.
sensor_map_t sensors_get_map(void);

// Request a re-scan of the OneWire bus on next task iteration.
void sensors_rescan(void);

// Swap two role assignments (by SENSOR_IDX_*) and persist to NVS.
bool sensors_swap_roles(int role_a, int role_b);

// Get current active OneWire GPIO pin.
int  sensors_get_gpio(void);

// Only allow explicitly supported OneWire pins; excludes reserved GPIO13.
bool sensors_gpio_allowed(int pin);

// Set active OneWire GPIO pin (persisted to NVS) and trigger re-scan.
void sensors_set_gpio(int pin);

#ifdef __cplusplus
}
#endif
