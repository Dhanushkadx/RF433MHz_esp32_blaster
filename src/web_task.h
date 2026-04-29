#pragma once
#include "types.h"

// ─── Enrollment portal (AP mode) ─────────────────────────────────────────────
// Starts SoftAP + captive DNS + AsyncWebServer.
// On successful form submit: saves credentials → reboots into STA mode.
void web_start_enrollment();

// ─── Settings portal (STA mode) ──────────────────────────────────────────────
// Starts AsyncWebServer on port 80 for sensor management.
// Must be called after WiFi.begin() so localIP is available.
void web_start_settings(SystemConfig* sysConfig, SensorConfig* sensors, uint8_t* sensorCount);

// ─── WebSocket push (called from MQTT task after each RF event) ──────────────
// Broadcasts a real-time state update to all connected browser clients.
// Safe to call from any FreeRTOS task; no-op when no clients are connected.
void web_ws_notify(uint8_t sensorIdx, bool state);
