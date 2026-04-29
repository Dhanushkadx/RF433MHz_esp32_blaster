#pragma once
#include <stdint.h>

#define FW_VERSION   "2.0.0"
#define MAX_SENSORS  16
#define PIN_RF433MH    14       // DATA pin of 433 MHz receiver module

// ─── Persisted system config (WiFi + MQTT credentials) ───────────────────────
struct SystemConfig {
    char     wifiSsid[64];
    char     wifiPass[64];
    char     mqttBroker[64];
    uint16_t mqttPort;
    char     mqttUser[32];
    char     mqttPass[32];
    bool     enrolled;          // false = boot into AP enrollment mode
};

// ─── Per-sensor config (stored in LittleFS, user-editable via web portal) ────
struct SensorConfig {
    char     id[20];            // slug: "sensor_00" … "sensor_15"
    char     name[32];          // user-friendly name shown in HA
    char     deviceClass[20];   // HA binary_sensor device_class
    uint32_t code;              // raw RCSwitch decimal value, 0 = unassigned
    uint32_t autoOffMs;         // firmware auto-off timeout ms (0 = disabled)
    uint32_t retriggerMs;       // minimum ms between accepted triggers (0 = disabled)
    bool     enabled;
};

// ─── Inter-task message: RF task → WiFi/MQTT task ────────────────────────────
struct RfEvent {
    uint8_t sensorIdx;
    bool    state;
};
