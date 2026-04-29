#pragma once
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

// RF task → WiFi/MQTT task: sensor ON/OFF state changes
extern QueueHandle_t     xRfEventQueue;

// Mutex protecting g_sensors[] and g_sensorCount (read/written by RF task,
// MQTT task, and AsyncWebServer handler callbacks)
extern SemaphoreHandle_t xSensorMutex;

void queues_init();
