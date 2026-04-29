#pragma once
#include "types.h"

// Call once from main before starting tasks
void wifi_mqtt_init(SystemConfig* sysConfig, SensorConfig* sensors, uint8_t* sensorCount);

// FreeRTOS task function — do not call directly, use xTaskCreatePinnedToCore
void wifi_mqtt_task(void* arg);

// Safe to call from any task (reads a volatile flag, no mutex needed)
bool mqtt_is_connected();

// Returns the 12-hex-char MAC-based device ID (set during init, immutable after)
const char* mqtt_device_id();
