#include "mqtt_handler.h"
#include "queues.h"
#include "logger.h"
#include "rf_handler.h"
#include "web_task.h"
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Arduino.h>

#ifdef MQTT_SECURE
  #include <WiFiClientSecure.h>
  static WiFiClientSecure s_netClient;
#else
  static WiFiClient s_netClient;
#endif

static PubSubClient s_mqtt(s_netClient);

static SystemConfig* s_sys          = nullptr;
static SensorConfig* s_sensors      = nullptr;
static uint8_t*      s_sensorCount  = nullptr;

static char          s_deviceId[13] = {};    // 12-char MAC hex
static char          s_baseTopic[44]= {};    // "rf433/{mac}"
static char          s_statTopic[52]= {};    // "rf433/{mac}/stat"

static volatile bool s_connected    = false;
static unsigned long s_lastWifiTry  = 0;
static unsigned long s_lastMqttTry  = 0;

// ─── Public accessors ────────────────────────────────────────────────────────

bool        mqtt_is_connected() { return s_connected; }
const char* mqtt_device_id()    { return s_deviceId;  }

// ─── Topic builders ──────────────────────────────────────────────────────────

static void stateTopic(uint8_t idx, char* buf, size_t len) {
    snprintf(buf, len, "%s/sensor/%s/state", s_baseTopic, s_sensors[idx].id);
}

static void discoveryTopic(uint8_t idx, char* buf, size_t len) {
    // homeassistant/binary_sensor/<object_id>/config
    snprintf(buf, len, "homeassistant/binary_sensor/rf433_%s_%s/config",
             s_deviceId, s_sensors[idx].id);
}

// ─── HA auto-discovery ───────────────────────────────────────────────────────
// Payload follows HA MQTT discovery spec (2023.8+):
//   required: device + origin objects, unique_id, state_topic
// https://www.home-assistant.io/integrations/mqtt/#mqtt-discovery

static void publishDiscovery(uint8_t idx) {
    char sTopic[80];
    stateTopic(idx, sTopic, sizeof(sTopic));

    // Use DynamicJsonDocument because total size (with device/origin) is ~600 B
    DynamicJsonDocument doc(768);

    doc["name"]               = s_sensors[idx].name;
    doc["unique_id"]          = String("rf433_") + s_deviceId + "_" + s_sensors[idx].id;
    doc["state_topic"]        = sTopic;
    doc["payload_on"]         = "ON";
    doc["payload_off"]        = "OFF";
    doc["device_class"]       = s_sensors[idx].deviceClass;
    doc["availability_topic"] = s_statTopic;
    doc["payload_available"]  = "online";
    doc["payload_not_available"] = "offline";

    // off_delay: let HA auto-reset the sensor state after the configured timeout
    if (s_sensors[idx].autoOffMs > 0) {
        doc["off_delay"] = s_sensors[idx].autoOffMs / 1000;
    }

    // device object — identifies the gateway hardware in HA device registry
    JsonObject dev       = doc.createNestedObject("device");
    dev["name"]          = String("RF433 Gateway (") + s_deviceId + ")";
    JsonArray ids        = dev.createNestedArray("identifiers");
    ids.add(String("rf433_") + s_deviceId);
    dev["model"]         = "ESP32 RF433 Blaster";
    dev["manufacturer"]  = "BlackWire";
    dev["sw_version"]    = FW_VERSION;
    dev["configuration_url"] = String("http://") + WiFi.localIP().toString();

    // origin object — required since HA 2023.8
    JsonObject orig      = doc.createNestedObject("origin");
    orig["name"]         = "RF433 MQTT Gateway";
    orig["sw_version"]   = FW_VERSION;

    char payload[768];
    size_t n = serializeJson(doc, payload, sizeof(payload));

    char dTopic[100];
    discoveryTopic(idx, dTopic, sizeof(dTopic));

    if (!s_mqtt.publish(dTopic, (uint8_t*)payload, n, true)) {
        LOG_LOGF("[MQTT] Discovery FAILED (buffer?): %s\n", s_sensors[idx].name);
    } else {
        LOG_LOGF("[MQTT] Discovery sent: %s\n", s_sensors[idx].name);
    }
}

static void publishState(uint8_t idx, bool on) {
    char topic[80];
    stateTopic(idx, topic, sizeof(topic));
    s_mqtt.publish(topic, on ? "ON" : "OFF", true);   // retained
    LOG_LOGF("[MQTT] %s → %s\n", s_sensors[idx].name, on ? "ON" : "OFF");
}

// ─── Discovery broadcast ─────────────────────────────────────────────────────
// Sends discovery + current state for every enabled, configured sensor.
// Called both on fresh MQTT connect and when HA signals it has restarted.

static void publishAllDiscovery() {
    if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        for (uint8_t i = 0; i < *s_sensorCount; i++) {
            if (!s_sensors[i].enabled || s_sensors[i].code == 0) continue;
            publishDiscovery(i);
            publishState(i, rf_sensor_state(i));
            vTaskDelay(pdMS_TO_TICKS(30));  // small gap to avoid broker flood
        }
        xSemaphoreGive(xSensorMutex);
    }
}

// ─── MQTT incoming message callback ──────────────────────────────────────────
// HA publishes "online" to homeassistant/status whenever it (re)starts.
// The spec requires devices to re-send discovery in response so that entities
// reappear in HA after a restart without needing to reboot the ESP32.
// https://www.home-assistant.io/integrations/mqtt/#use-the-birth-and-will-messages-to-trigger-discovery

static void onMqttMessage(const char* topic, uint8_t* payload, unsigned int len) {
    if (strncmp((char*)payload, "online", len) == 0) {
        LOG_PRINTLN("[MQTT] HA restarted (homeassistant/status = online) — re-publishing discovery");
        publishAllDiscovery();
    }
}

// ─── Connection handlers ─────────────────────────────────────────────────────

static void onMqttConnected() {
    s_connected = true;
    s_mqtt.publish(s_statTopic, "online", true);

    // Subscribe to HA's birth topic so we can re-send discovery after HA restarts
    s_mqtt.subscribe("homeassistant/status");
    LOG_PRINTLN("[MQTT] Connected → subscribed to homeassistant/status");

    LOG_PRINTLN("[MQTT] Sending discovery for all enabled sensors");
    publishAllDiscovery();
}

static void handleWifi() {
    if (WiFi.status() == WL_CONNECTED) return;
    s_connected = false;

    unsigned long now = millis();
    if (now - s_lastWifiTry < 10000) return;
    s_lastWifiTry = now;

    LOG_PRINTLN("[WiFi] Reconnecting...");
    WiFi.disconnect(true);
    vTaskDelay(pdMS_TO_TICKS(500));
    WiFi.begin(s_sys->wifiSsid, s_sys->wifiPass);
}

static void handleMqtt() {
    if (s_mqtt.connected()) {
        s_mqtt.loop();
        return;
    }
    s_connected = false;

    unsigned long now = millis();
    if (now - s_lastMqttTry < 5000) return;
    s_lastMqttTry = now;

    char clientId[32];
    snprintf(clientId, sizeof(clientId), "rf433-gw-%s", s_deviceId);
    LOG_PRINT("[MQTT] Connecting...");

    bool ok = (strlen(s_sys->mqttUser) > 0)
        ? s_mqtt.connect(clientId, s_sys->mqttUser, s_sys->mqttPass,
                         s_statTopic, 1, true, "offline")
        : s_mqtt.connect(clientId, nullptr, nullptr,
                         s_statTopic, 1, true, "offline");

    if (ok) {
        LOG_PRINTLN(" OK");
        onMqttConnected();
    } else {
        LOG_LOGF(" FAIL rc=%d\n", s_mqtt.state());
    }
}

static void drainRfQueue() {
    RfEvent ev;
    while (xQueueReceive(xRfEventQueue, &ev, 0) == pdTRUE) {
        /* Push to WebSocket clients regardless of MQTT connection status */
        web_ws_notify(ev.sensorIdx, ev.state);

        if (!s_mqtt.connected()) continue;
        if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            publishState(ev.sensorIdx, ev.state);
            xSemaphoreGive(xSensorMutex);
        }
    }
}

// ─── Task entry point ────────────────────────────────────────────────────────

void wifi_mqtt_init(SystemConfig* sysConfig, SensorConfig* sensors, uint8_t* sensorCount) {
    s_sys         = sysConfig;
    s_sensors     = sensors;
    s_sensorCount = sensorCount;

    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(s_deviceId,  sizeof(s_deviceId),  "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(s_baseTopic, sizeof(s_baseTopic), "rf433/%s", s_deviceId);
    snprintf(s_statTopic, sizeof(s_statTopic), "%s/stat", s_baseTopic);

    LOG_LOGF("[MQTT] Device ID: %s\n", s_deviceId);
    LOG_LOGF("[MQTT] Base topic: %s\n", s_baseTopic);
}

void wifi_mqtt_task(void* /*arg*/) {
    LOG_LOGF("[MQTT] Task started on core %d\n", xPortGetCoreID());

#ifdef MQTT_SECURE
  #ifdef MQTT_TLS_INSECURE
    s_netClient.setInsecure();
    LOG_PRINTLN("[MQTT] TLS mode: insecure (no cert check)");
  #else
    // Provide your CA cert here:
    // s_netClient.setCACert(MY_CA_CERT);
    s_netClient.setInsecure();   // change to setCACert() for production
    LOG_PRINTLN("[MQTT] TLS mode: secure (add CA cert in mqtt_handler.cpp)");
  #endif
#endif

    s_mqtt.setServer(s_sys->mqttBroker, s_sys->mqttPort);
    s_mqtt.setCallback(onMqttMessage);   // handles homeassistant/status birth messages
    s_mqtt.setKeepAlive(60);
    s_mqtt.setBufferSize(1024);     // HA discovery payloads exceed 256-byte default

    // Initial WiFi connect (blocking up to 15 s, retried in loop after)
    WiFi.mode(WIFI_STA);
    WiFi.begin(s_sys->wifiSsid, s_sys->wifiPass);
    LOG_PRINT("[WiFi] Connecting");
    uint32_t t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) {
        vTaskDelay(pdMS_TO_TICKS(500));
        LOG_PRINT(".");
    }
    if (WiFi.status() == WL_CONNECTED) {
        LOG_LOGF("\n[WiFi] Connected  IP=%s  RSSI=%d dBm\n",
                 WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else {
        LOG_PRINTLN("\n[WiFi] Not connected yet, will retry");
    }

    for (;;) {
        handleWifi();
        if (WiFi.status() == WL_CONNECTED) {
            handleMqtt();
            drainRfQueue();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
