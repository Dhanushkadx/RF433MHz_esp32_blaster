/*
 * web_task.cpp — HTTP server for the RF433 MQTT Gateway
 *
 * Single AsyncWebServer instance (BlackWire style) shared across both modes.
 * Routes registered depend on which mode boots:
 *   • Enrollment (AP)  — captive portal + enroll.html + /save + /api/wifi/scan
 *   • Settings  (STA)  — REST API + WebSocket + index.html
 *
 * Only ONE of web_start_enrollment() or web_start_settings() is ever called
 * per boot, so there is no route conflict.
 */

#include "web_task.h"
#include "config_manager.h"
#include "queues.h"
#include "rf_handler.h"
#include "mqtt_handler.h"
#include "logger.h"
#include <WiFi.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <Arduino.h>

/* ── Shared server objects (BlackWire style — single instance) ───────────── */
static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static DNSServer      dnsServer;   /* only started in enrollment mode */

/* ── Module-level pointers set by web_start_settings() ─────────────────── */
static SystemConfig* g_sys     = nullptr;
static SensorConfig* g_sensors = nullptr;
static uint8_t*      g_count   = nullptr;

/* ──────────────────────────────────────────────────────────────────────────
 * Helper: send a JSON string as a 200 response
 * ────────────────────────────────────────────────────────────────────────── */
static inline void sendJson(AsyncWebServerRequest* req, const String& json) {
    req->send(200, "application/json", json);
}

/* ──────────────────────────────────────────────────────────────────────────
 * Helper: WiFi scan → JSON array
 * Blocks ~2-4 s; MQTT may briefly drop but will auto-reconnect.
 * Uses ArduinoJson so SSIDs with quotes / backslashes are safely escaped.
 * ────────────────────────────────────────────────────────────────────────── */
static String buildWifiScanJson() {
    int n = WiFi.scanNetworks();

    DynamicJsonDocument doc(4096);
    JsonArray arr = doc.to<JsonArray>();
    for (int i = 0; i < n && i < 32; i++) {
        JsonObject net = arr.createNestedObject();
        net["ssid"]   = WiFi.SSID(i);
        net["rssi"]   = WiFi.RSSI(i);
        net["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
    }
    WiFi.scanDelete();

    String json;
    serializeJson(doc, json);
    return json;
}


/* ══════════════════════════════════════════════════════════════════════════
 * ENROLLMENT PORTAL  (AP mode)
 * Never returns — reboots after credentials are saved.
 * ══════════════════════════════════════════════════════════════════════════ */

void web_start_enrollment() {

    uint8_t mac[6];
    WiFi.macAddress(mac);
    char apSsid[20];
    snprintf(apSsid, sizeof(apSsid), "RF433-%02X%02X", mac[4], mac[5]);

    /* WIFI_AP_STA keeps the STA radio alive so WiFi.scanNetworks() works */
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(apSsid);
    LOG_LOGF("[AP] SSID: %s   IP: %s\n", apSsid, WiFi.softAPIP().toString().c_str());

    dnsServer.start(53, "*", WiFi.softAPIP());

    /* WiFi scan */
    server.on("/api/wifi/scan", HTTP_GET, [](AsyncWebServerRequest* req) {
        sendJson(req, buildWifiScanJson());
    });

    /* Save credentials and reboot — JSON body via 3-callback form */
    server.on("/save", HTTP_POST,
        [](AsyncWebServerRequest* req) {},
        nullptr,
        [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t, size_t) {
            StaticJsonDocument<512> doc;
            if (deserializeJson(doc, data, len)) {
                req->send(400, "application/json", "{\"error\":\"invalid JSON\"}");
                return;
            }
            SystemConfig sys{};
            strlcpy(sys.wifiSsid,   doc["wifi_ssid"] | "", sizeof(sys.wifiSsid));
            strlcpy(sys.wifiPass,   doc["wifi_pass"] | "", sizeof(sys.wifiPass));
            strlcpy(sys.mqttBroker, doc["mqtt_host"] | "", sizeof(sys.mqttBroker));
            sys.mqttPort = doc["mqtt_port"] | 1883;
            strlcpy(sys.mqttUser,   doc["mqtt_user"] | "", sizeof(sys.mqttUser));
            strlcpy(sys.mqttPass,   doc["mqtt_pass"] | "", sizeof(sys.mqttPass));
            sys.enrolled = true;
            config_save(sys);
            req->send(200, "application/json", "{\"ok\":true}");
            LOG_PRINTLN("[AP] Credentials saved — rebooting");
            delay(1000);
            ESP.restart();
        }
    );

    /* Captive portal probes — redirect every OS's connectivity check to setup page */
    auto captive = [](AsyncWebServerRequest* req) { req->redirect("/enroll.html"); };
    server.on("/generate_204",        HTTP_GET, captive);   /* Android  */
    server.on("/hotspot-detect.html", HTTP_GET, captive);   /* iOS      */
    server.on("/ncsi.txt",            HTTP_GET, captive);   /* Windows  */
    server.on("/connecttest.txt",     HTTP_GET, captive);   /* Windows  */
    server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
        req->redirect("/enroll.html");
    });
    server.onNotFound([](AsyncWebServerRequest* req) { req->redirect("/enroll.html"); });

    /* Static files from LittleFS — enroll.html is the entry point */
    server.serveStatic("/", LittleFS, "/").setDefaultFile("enroll.html");

    server.begin();
    LOG_PRINTLN("[AP] Enrollment portal ready — connect to AP and open a browser");

    for (;;) {
        dnsServer.processNextRequest();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}


/* ══════════════════════════════════════════════════════════════════════════
 * SETTINGS PORTAL  (STA mode) — REST API + WebSocket
 * ══════════════════════════════════════════════════════════════════════════ */

/* ── GET /api/sensors ─────────────────────────────────────────────────────── */
static void handleGetSensors(AsyncWebServerRequest* req) {
    DynamicJsonDocument doc(4096);
    JsonArray arr = doc.to<JsonArray>();

    if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        for (uint8_t i = 0; i < *g_count; i++) {
            const SensorConfig& s = g_sensors[i];
            JsonObject obj      = arr.createNestedObject();
            obj["slot"]         = i;
            obj["id"]           = s.id;
            obj["name"]         = s.name;
            obj["device_class"] = s.deviceClass;
            obj["code"]         = s.code;
            obj["auto_off"]     = s.autoOffMs;
            obj["retrigger"]    = s.retriggerMs;
            obj["enabled"]      = s.enabled;
            obj["state"]        = rf_sensor_state(i);
        }
        xSemaphoreGive(xSensorMutex);
    }

    String out;
    serializeJson(doc, out);
    sendJson(req, out);
}

/* ── POST /api/sensor ─────────────────────────────────────────────────────── */
static void handlePostSensor(AsyncWebServerRequest* req,
                              uint8_t* data, size_t len, size_t, size_t) {
    StaticJsonDocument<512> doc;
    if (deserializeJson(doc, data, len)) {
        req->send(400, "application/json", "{\"error\":\"invalid JSON\"}"); return;
    }
    uint8_t slot = doc["slot"] | 255;
    if (slot >= MAX_SENSORS) {
        req->send(400, "application/json", "{\"error\":\"slot out of range\"}"); return;
    }
    if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        SensorConfig& s = g_sensors[slot];
        if (doc.containsKey("name"))         strlcpy(s.name,        doc["name"],         sizeof(s.name));
        if (doc.containsKey("device_class")) strlcpy(s.deviceClass, doc["device_class"], sizeof(s.deviceClass));
        if (doc.containsKey("code"))         s.code         = doc["code"];
        if (doc.containsKey("auto_off"))     s.autoOffMs    = doc["auto_off"];
        if (doc.containsKey("retrigger"))    s.retriggerMs  = doc["retrigger"];
        if (doc.containsKey("enabled"))      s.enabled      = doc["enabled"];
        sensors_save(g_sensors, *g_count);
        xSemaphoreGive(xSensorMutex);
    }
    sendJson(req, "{\"ok\":true}");
}

/* ── GET /api/learn/start?idx=N ───────────────────────────────────────────── */
static void handleLearnStart(AsyncWebServerRequest* req) {
    if (!req->hasParam("idx")) {
        req->send(400, "application/json", "{\"error\":\"missing idx\"}"); return;
    }
    uint8_t idx = (uint8_t)req->getParam("idx")->value().toInt();
    if (idx >= MAX_SENSORS) {
        req->send(400, "application/json", "{\"error\":\"idx out of range\"}"); return;
    }
    rf_learn_start(idx);
    sendJson(req, "{\"ok\":true}");
}

/* ── GET /api/learn/status ────────────────────────────────────────────────── */
static void handleLearnStatus(AsyncWebServerRequest* req) {
    uint32_t code;
    if (rf_learn_status(&code)) {
        if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            sensors_save(g_sensors, *g_count);
            xSemaphoreGive(xSensorMutex);
        }
        char json[48];
        snprintf(json, sizeof(json), "{\"done\":true,\"code\":%lu}", (unsigned long)code);
        sendJson(req, json);
    } else {
        sendJson(req, "{\"done\":false}");
    }
}

/* ── GET /api/learn/cancel ────────────────────────────────────────────────── */
static void handleLearnCancel(AsyncWebServerRequest* req) {
    rf_learn_cancel();
    sendJson(req, "{\"ok\":true}");
}

/* ── GET /api/status ──────────────────────────────────────────────────────── */
static void handleStatus(AsyncWebServerRequest* req) {
    StaticJsonDocument<384> doc;
    doc["wifi_ssid"]      = g_sys->wifiSsid;
    doc["ip"]             = WiFi.localIP().toString();
    doc["rssi"]           = WiFi.RSSI();
    doc["mqtt_broker"]    = g_sys->mqttBroker;
    doc["mqtt_port"]      = g_sys->mqttPort;
    doc["mqtt_connected"] = mqtt_is_connected();
    doc["device_id"]      = mqtt_device_id();
    doc["fw_version"]     = FW_VERSION;
    doc["uptime_s"]       = (unsigned long)(millis() / 1000);
    doc["free_heap"]      = (unsigned long)ESP.getFreeHeap();
    String out;
    serializeJson(doc, out);
    sendJson(req, out);
}

/* ── GET /api/settings ────────────────────────────────────────────────────── */
static void handleGetSettings(AsyncWebServerRequest* req) {
    StaticJsonDocument<256> doc;
    doc["wifi_ssid"] = g_sys->wifiSsid;
    doc["mqtt_host"] = g_sys->mqttBroker;
    doc["mqtt_port"] = g_sys->mqttPort;
    doc["mqtt_user"] = g_sys->mqttUser;
    String out;
    serializeJson(doc, out);
    sendJson(req, out);
}

/* ── POST /api/settings/save ──────────────────────────────────────────────── */
static void handleSaveSettings(AsyncWebServerRequest* req,
                                uint8_t* data, size_t len, size_t, size_t) {
    StaticJsonDocument<512> doc;
    if (deserializeJson(doc, data, len)) {
        req->send(400, "application/json", "{\"error\":\"invalid JSON\"}"); return;
    }
    strlcpy(g_sys->wifiSsid,   doc["wifi_ssid"] | g_sys->wifiSsid,   sizeof(g_sys->wifiSsid));
    strlcpy(g_sys->mqttBroker, doc["mqtt_host"] | g_sys->mqttBroker, sizeof(g_sys->mqttBroker));
    g_sys->mqttPort = doc["mqtt_port"] | g_sys->mqttPort;
    strlcpy(g_sys->mqttUser,   doc["mqtt_user"] | g_sys->mqttUser,   sizeof(g_sys->mqttUser));
    const char* wp = doc["wifi_pass"]; if (wp && *wp) strlcpy(g_sys->wifiPass, wp, sizeof(g_sys->wifiPass));
    const char* mp = doc["mqtt_pass"]; if (mp && *mp) strlcpy(g_sys->mqttPass, mp, sizeof(g_sys->mqttPass));
    config_save(*g_sys);
    sendJson(req, "{\"ok\":true}");
    LOG_PRINTLN("[Web] Settings saved — rebooting");
    delay(1000);
    ESP.restart();
}

/* ── GET /api/wifi/scan ───────────────────────────────────────────────────── */
static void handleWifiScan(AsyncWebServerRequest* req) {
    sendJson(req, buildWifiScanJson());
}

/* ── GET /api/reset ───────────────────────────────────────────────────────── */
static void handleReset(AsyncWebServerRequest* req) {
    sendJson(req, "{\"ok\":true}");
    delay(500);
    config_factory_reset();
}

/* ──────────────────────────────────────────────────────────────────────────
 * WebSocket push — called from MQTT task after every RF event
 * ────────────────────────────────────────────────────────────────────────── */

void web_ws_notify(uint8_t sensorIdx, bool state) {
    ws.cleanupClients();
    if (ws.count() == 0) return;
    char buf[56];
    snprintf(buf, sizeof(buf), "{\"type\":\"state\",\"slot\":%u,\"state\":%s}",
             (unsigned)sensorIdx, state ? "true" : "false");
    ws.textAll(buf);
}

static void wsSendSnapshot(AsyncWebSocketClient* client) {
    if (!g_sensors || !g_count) return;
    String msg = "{\"type\":\"snapshot\",\"states\":[";
    if (xSemaphoreTake(xSensorMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        for (uint8_t i = 0; i < *g_count; i++) {
            if (i) msg += ',';
            msg += rf_sensor_state(i) ? "true" : "false";
        }
        xSemaphoreGive(xSensorMutex);
    }
    msg += "]}";
    client->text(msg);
}

/* ── web_start_settings() ─────────────────────────────────────────────────── */
void web_start_settings(SystemConfig* sysConfig,
                        SensorConfig* sensors,
                        uint8_t*      sensorCount) {
    g_sys     = sysConfig;
    g_sensors = sensors;
    g_count   = sensorCount;

    server.on("/api/sensors",      HTTP_GET, handleGetSensors);
    server.on("/api/status",       HTTP_GET, handleStatus);
    server.on("/api/settings",     HTTP_GET, handleGetSettings);
    server.on("/api/learn/start",  HTTP_GET, handleLearnStart);
    server.on("/api/learn/status", HTTP_GET, handleLearnStatus);
    server.on("/api/learn/cancel", HTTP_GET, handleLearnCancel);
    server.on("/api/wifi/scan",    HTTP_GET, handleWifiScan);
    server.on("/api/reset",        HTTP_GET, handleReset);

    server.on("/api/sensor",        HTTP_POST,
        [](AsyncWebServerRequest* r) {}, nullptr, handlePostSensor);
    server.on("/api/settings/save", HTTP_POST,
        [](AsyncWebServerRequest* r) {}, nullptr, handleSaveSettings);

    ws.onEvent([](AsyncWebSocket*, AsyncWebSocketClient* client,
                  AwsEventType type, void*, uint8_t*, size_t) {
        if (type == WS_EVT_CONNECT) {
            LOG_LOGF("[WS] Client #%u connected\n", client->id());
            wsSendSnapshot(client);
        } else if (type == WS_EVT_DISCONNECT) {
            LOG_LOGF("[WS] Client #%u disconnected\n", client->id());
        }
    });
    server.addHandler(&ws);

    server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");
    server.onNotFound([](AsyncWebServerRequest* r) { r->redirect("/"); });

    server.begin();
    LOG_LOGF("[Web] Settings portal: http://%s\n",
             WiFi.localIP().toString().c_str());
}
