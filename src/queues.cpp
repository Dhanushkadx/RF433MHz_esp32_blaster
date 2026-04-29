#include "queues.h"
#include "types.h"

QueueHandle_t     xRfEventQueue = nullptr;
SemaphoreHandle_t xSensorMutex  = nullptr;

void queues_init() {
    xRfEventQueue = xQueueCreate(16, sizeof(RfEvent));
    xSensorMutex  = xSemaphoreCreateMutex();
}
