#include <Arduino.h>
#include <WiFi.h>
#include "logger.h"
#include "types.h"
#include "queues.h"
#include "config_manager.h"
#include "rf_handler.h"
#include "mqtt_handler.h"
#include "web_task.h"

// ─── Global shared state (protected by xSensorMutex where noted) ─────────────
static SystemConfig g_sys;
static SensorConfig g_sensors[MAX_SENSORS];
static uint8_t      g_sensorCount = MAX_SENSORS;   // always full set of slots

// ─── FreeRTOS task stacks ─────────────────────────────────────────────────────
#ifdef MQTT_SECURE
  #define WIFI_MQTT_STACK 20480   // TLS session needs ~16 KB headroom
#else
  #define WIFI_MQTT_STACK  8192
#endif

void setup() {
    LOG_INIT();
    LOG_PRINTLN("\n\n=== RF433 MQTT Gateway " FW_VERSION " ===");

    // ── Queues + mutex must exist before any task touches shared data ─────────
    queues_init();

    // ── Load persisted configuration from LittleFS ────────────────────────────
    bool cfgOk = config_load(g_sys);
    sensors_load(g_sensors, g_sensorCount);

    // ── Boot mode decision ────────────────────────────────────────────────────
    if (!cfgOk || !g_sys.enrolled) {
        LOG_PRINTLN("[SYS] Not enrolled — starting AP enrollment portal");
        // web_start_enrollment() never returns; it restarts when done.
        web_start_enrollment();
        return;   // never reached
    }

    LOG_PRINTLN("[SYS] Enrolled — starting in station mode");

    // ── RF task  (core 1, priority 5 — services RCSwitch interrupts quickly) ──
    rf_task_init(g_sensors, &g_sensorCount);
    xTaskCreatePinnedToCore(
        rf_task,
        "RF",
        4096,
        nullptr,
        5,
        nullptr,
        1   // core 1
    );

    // ── WiFi + MQTT task  (core 0, priority 3) ────────────────────────────────
    wifi_mqtt_init(&g_sys, g_sensors, &g_sensorCount);
    xTaskCreatePinnedToCore(
        wifi_mqtt_task,
        "WiFi-MQTT",
        WIFI_MQTT_STACK,
        nullptr,
        3,
        nullptr,
        0   // core 0
    );

    // ── Settings web portal (AsyncWebServer uses its own internal tasks) ──────
    // Give WiFi task a moment to connect before we read localIP
    uint32_t t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 20000) {
        delay(200);
    }
    web_start_settings(&g_sys, g_sensors, &g_sensorCount);

    LOG_PRINTLN("[SYS] All tasks running");
}

void loop() {
    // All work is done in FreeRTOS tasks and AsyncWebServer callbacks.
    // Keep loop() idle so it doesn't starve the idle task.
    vTaskDelay(pdMS_TO_TICKS(1000));
}
