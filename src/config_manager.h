#pragma once
#include "types.h"

// All functions are safe to call from any task; internal LittleFS operations
// happen on the calling task's stack (keep stack ≥ 4096 for the caller).

bool config_load(SystemConfig& sys);
bool config_save(const SystemConfig& sys);

bool sensors_load(SensorConfig* sensors, uint8_t& count);
bool sensors_save(const SensorConfig* sensors, uint8_t count);

// Wipe both files and reboot into enrollment mode
void config_factory_reset();
