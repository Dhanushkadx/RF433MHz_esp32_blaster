#pragma once
#include "types.h"

// Call once from main before starting tasks
void rf_task_init(SensorConfig* sensors, uint8_t* sensorCount);

// FreeRTOS task function — do not call directly, use xTaskCreatePinnedToCore
void rf_task(void* arg);

// ─── Learn mode (called from web portal handler callbacks) ───────────────────
// Start capturing the next received E1527 code into slot slotIdx
void rf_learn_start(uint8_t slotIdx);

// Poll result: returns true and fills outCode when a code has been captured.
// Clears the done flag on first successful read.
bool rf_learn_status(uint32_t* outCode);

void rf_learn_cancel();

// Query current ON/OFF state of a sensor (safe to call from any context)
bool rf_sensor_state(uint8_t idx);
