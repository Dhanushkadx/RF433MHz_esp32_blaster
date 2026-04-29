#include "config_manager.h"
#include "logger.h"
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <Arduino.h>

#define PATH_SYS     "/config.json"
#define PATH_SENSORS "/sensors.json"

static bool s_fsReady = false;

static bool ensureFS() {
    if (s_fsReady) return true;
    // true = format partition if mount fails (handles first boot automatically)
    if (!LittleFS.begin(true)) {
        LOG_PRINTLN("[FS] LittleFS mount FAILED");
        return false;
    }
    s_fsReady = true;
    LOG_PRINTLN("[FS] LittleFS mounted");
    return true;
}

// ─── System config ───────────────────────────────────────────────────────────

bool config_load(SystemConfig& sys) {
    memset(&sys, 0, sizeof(sys));
    if (!ensureFS()) return false;

    File f = LittleFS.open(PATH_SYS, "r");
    if (!f) { LOG_PRINTLN("[FS] config.json not found"); return false; }

    StaticJsonDocument<512> doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) { LOG_LOGF("[FS] config parse err: %s\n", err.c_str()); return false; }

    strlcpy(sys.wifiSsid,   doc["wifi_ssid"]  | "", sizeof(sys.wifiSsid));
    strlcpy(sys.wifiPass,   doc["wifi_pass"]  | "", sizeof(sys.wifiPass));
    strlcpy(sys.mqttBroker, doc["mqtt_host"]  | "", sizeof(sys.mqttBroker));
    sys.mqttPort = doc["mqtt_port"]  | 1883;
    strlcpy(sys.mqttUser,   doc["mqtt_user"]  | "", sizeof(sys.mqttUser));
    strlcpy(sys.mqttPass,   doc["mqtt_pass"]  | "", sizeof(sys.mqttPass));
    sys.enrolled = doc["enrolled"]   | false;

    LOG_LOGF("[FS] Config: ssid=%s  broker=%s:%d  enrolled=%d\n",
             sys.wifiSsid, sys.mqttBroker, sys.mqttPort, sys.enrolled);
    return true;
}

bool config_save(const SystemConfig& sys) {
    if (!ensureFS()) return false;

    StaticJsonDocument<512> doc;
    doc["wifi_ssid"]  = sys.wifiSsid;
    doc["wifi_pass"]  = sys.wifiPass;
    doc["mqtt_host"]  = sys.mqttBroker;
    doc["mqtt_port"]  = sys.mqttPort;
    doc["mqtt_user"]  = sys.mqttUser;
    doc["mqtt_pass"]  = sys.mqttPass;
    doc["enrolled"]   = sys.enrolled;

    File f = LittleFS.open(PATH_SYS, "w");
    if (!f) { LOG_PRINTLN("[FS] Cannot write config.json"); return false; }
    serializeJson(doc, f);
    f.close();
    LOG_PRINTLN("[FS] config.json saved");
    return true;
}

// ─── Sensor list ─────────────────────────────────────────────────────────────

bool sensors_load(SensorConfig* sensors, uint8_t& count) {
    count = 0;
    if (!ensureFS()) return false;

    // Pre-fill all slots with defaults so they always exist
    for (uint8_t i = 0; i < MAX_SENSORS; i++) {
        memset(&sensors[i], 0, sizeof(SensorConfig));
        snprintf(sensors[i].id, sizeof(sensors[i].id), "sensor_%02d", i);
        snprintf(sensors[i].name, sizeof(sensors[i].name), "Sensor %d", i);
        strlcpy(sensors[i].deviceClass, "motion", sizeof(sensors[i].deviceClass));
        sensors[i].code         = 0;
        sensors[i].autoOffMs    = 30000;
        sensors[i].retriggerMs  = 0;
        sensors[i].enabled      = false;
    }
    count = MAX_SENSORS;

    File f = LittleFS.open(PATH_SENSORS, "r");
    if (!f) { LOG_PRINTLN("[FS] sensors.json not found, using defaults"); return true; }

    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) { LOG_LOGF("[FS] sensors parse err: %s\n", err.c_str()); return false; }

    uint8_t loaded = 0;
    for (JsonObject obj : doc.as<JsonArray>()) {
        uint8_t i = obj["slot"] | loaded;
        if (i >= MAX_SENSORS) continue;
        strlcpy(sensors[i].id,          obj["id"]           | sensors[i].id,    sizeof(sensors[i].id));
        strlcpy(sensors[i].name,        obj["name"]         | sensors[i].name,  sizeof(sensors[i].name));
        strlcpy(sensors[i].deviceClass, obj["device_class"] | "motion",         sizeof(sensors[i].deviceClass));
        sensors[i].code        = obj["code"]       | 0;
        sensors[i].autoOffMs   = obj["auto_off"]   | 30000;
        sensors[i].retriggerMs = obj["retrigger"]  | 0;
        sensors[i].enabled     = obj["enabled"]    | false;
        loaded++;
    }
    LOG_LOGF("[FS] Loaded %d sensor records\n", loaded);
    return true;
}

bool sensors_save(const SensorConfig* sensors, uint8_t count) {
    if (!ensureFS()) return false;

    DynamicJsonDocument doc(4096);
    JsonArray arr = doc.to<JsonArray>();
    for (uint8_t i = 0; i < count; i++) {
        JsonObject obj      = arr.createNestedObject();
        obj["slot"]         = i;
        obj["id"]           = sensors[i].id;
        obj["name"]         = sensors[i].name;
        obj["device_class"] = sensors[i].deviceClass;
        obj["code"]         = sensors[i].code;
        obj["auto_off"]     = sensors[i].autoOffMs;
        obj["retrigger"]    = sensors[i].retriggerMs;
        obj["enabled"]      = sensors[i].enabled;
    }

    File f = LittleFS.open(PATH_SENSORS, "w");
    if (!f) { LOG_PRINTLN("[FS] Cannot write sensors.json"); return false; }
    serializeJson(doc, f);
    f.close();
    LOG_LOGF("[FS] sensors.json saved (%d slots)\n", count);
    return true;
}

void config_factory_reset() {
    if (!ensureFS()) return;
    LittleFS.remove(PATH_SYS);
    LittleFS.remove(PATH_SENSORS);
    LOG_PRINTLN("[FS] Factory reset — rebooting");
    delay(500);
    ESP.restart();
}
