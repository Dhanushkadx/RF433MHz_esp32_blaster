#include "rf_handler.h"
#include "queues.h"
#include "logger.h"
#include <RCSwitch.h>
#include <Arduino.h>

static RCSwitch s_sw;

// Shared sensor data (pointer into main's g_sensors / g_sensorCount)
static SensorConfig* s_sensors     = nullptr;
static uint8_t*      s_sensorCount = nullptr;

// Per-slot runtime state (only touched by this task or under xSensorMutex)
static bool     s_state[MAX_SENSORS]    = {};   // current ON/OFF
static uint32_t s_lastOnMs[MAX_SENSORS] = {};   // millis of last ON trigger

// ─── Learn mode state (written by this task, read by web handlers via mutex) ─
static volatile int8_t   s_learnSlot = -1;      // -1 = inactive
static volatile bool     s_learnDone = false;
static volatile uint32_t s_learnCode = 0;        // raw RCSwitch decimal value

// ─── Public init / accessors ─────────────────────────────────────────────────

void rf_task_init(SensorConfig* sensors, uint8_t* sensorCount) {
    s_sensors     = sensors;
    s_sensorCount = sensorCount;
}

bool rf_sensor_state(uint8_t idx) { return (idx < MAX_SENSORS) ? s_state[idx] : false; }

void rf_learn_start(uint8_t slotIdx) {
    s_learnDone = false;
    s_learnSlot = (int8_t)slotIdx;
    LOG_LOGF("[RF] Learn mode: slot %d — waiting for signal\n", slotIdx);
}

bool rf_learn_status(uint32_t* outCode) {
    if (!s_learnDone) return false;
    *outCode    = s_learnCode;
    s_learnDone = false;    // clear so next poll sees nothing until new learn
    return true;
}

void rf_learn_cancel() {
    s_learnSlot = -1;
    s_learnDone = false;
}

// ─── Sensor lookup ───────────────────────────────────────────────────────────

static int8_t findSensor(uint32_t code) {
    for (uint8_t i = 0; i < *s_sensorCount; i++) {
        if (!s_sensors[i].enabled)      continue;
        if (s_sensors[i].code == code)  return (int8_t)i;
    }
    return -1;
}

// ─── FreeRTOS task ───────────────────────────────────────────────────────────

void rf_task(void* /*arg*/) {
    s_sw.enableReceive(PIN_RF433MH);
    LOG_LOGF("[RF] Task started on core %d, GPIO %d\n", xPortGetCoreID(), PIN_RF433MH);

    for (;;) {
        if (s_sw.available()) {
            uint32_t code = (uint32_t)s_sw.getReceivedValue();
            s_sw.resetAvailable();

            if (code == 0) {
                LOG_PRINTLN("[RF] Undecoded frame — ignored");
                continue;
            }

            LOG_LOGF("[RF] RX code=%lu\n", (unsigned long)code);

            // ── Learn mode: store raw code for the designated slot ────────
            if (s_learnSlot >= 0) {
                uint8_t slot = (uint8_t)s_learnSlot;
                s_learnSlot  = -1;

                if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    s_sensors[slot].code = code;
                    xSemaphoreGive(xSensorMutex);
                }

                s_learnCode = code;
                s_learnDone = true;
                LOG_LOGF("[RF] Learned: slot=%d code=%lu\n", slot, (unsigned long)code);
                continue;
            }

            // ── Normal mode: look up sensor and push ON event ─────────────
            int8_t idx = -1;
            if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                idx = findSensor(code);
                xSemaphoreGive(xSensorMutex);
            }

            if (idx < 0) {
                LOG_LOGF("[RF] Unknown code=%lu (learn it via web portal)\n",
                         (unsigned long)code);
            } else {
                uint32_t now = millis();
                uint32_t rms = s_sensors[idx].retriggerMs;
                if (rms > 0 && (now - s_lastOnMs[idx]) < rms) {
                    LOG_LOGF("[RF] Debounce: %s (cooldown %lums)\n",
                             s_sensors[idx].id, (unsigned long)rms);
                } else {
                    s_lastOnMs[idx] = now;
                    if (!s_state[idx]) {
                        s_state[idx] = true;
                        RfEvent ev{ (uint8_t)idx, true };
                        xQueueSend(xRfEventQueue, &ev, pdMS_TO_TICKS(10));
                    } else {
                        LOG_LOGF("[RF] Retrigger: %s\n", s_sensors[idx].id);
                    }
                }
            }
        }

        // ── Auto-off: expire sensors whose timeout has elapsed ────────────
        uint32_t now = millis();
        for (uint8_t i = 0; i < MAX_SENSORS; i++) {
            if (!s_state[i])                 continue;
            if (s_sensors[i].autoOffMs == 0) continue;
            if (now - s_lastOnMs[i] >= s_sensors[i].autoOffMs) {
                s_state[i] = false;
                LOG_LOGF("[RF] Auto-off: %s\n", s_sensors[i].id);
                RfEvent ev{ i, false };
                xQueueSend(xRfEventQueue, &ev, pdMS_TO_TICKS(10));
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
