#include <atomic>
#include <Arduino.h>
#include <WiFi.h>
#include <Esp.h>
#include <ElegantOTA.h>
#include <ESPAsyncWebServer.h>
#include "AsyncJson.h"
extern "C" {
	#include "freertos/FreeRTOS.h"
	#include "freertos/timers.h"
}
#include "ArduinoJson.h"

#include "hoermann.h"
#include "preferences_handler.h"
#include "sensor_manager.h"
#include "io_manager.h"
#include "mqtt_handler.h"
#include "../WebUI/index_html.h"
#include "../WebUI/flows_html.h"
#include "../WebUI/i18n_assets.h"
#include "wled_flows.h"
WledFlows wledFlows;

// ============================================================================
// Global objects
// ============================================================================

AsyncWebServer server(80);
AsyncEventSource events("/events");
PreferenceHandler prefHandler;
Preferences *localPrefs = nullptr;
SensorManager sensorManager;
IoManager ioManager;
MqttHandler mqttHandler;

TimerHandle_t wifiReconnectTimer;

// ============================================================================
// Reset Button
// ============================================================================

TimerHandle_t resetTimer;

#define RESET_PIN 0
#define SENSOR_DISABLE_COUNT 3
#define RESET_PRESS_COUNT 5
#define RESET_TIME_WINDOW 6000  // 6 seconds window
#define DEBOUNCE_DELAY 50      // 500ms debounce

volatile int pressCount = 0;
volatile unsigned long firstPressTime = 0;
volatile unsigned long lastPressTime = 0;
volatile bool resetTriggered = false;
volatile bool sensorDisableTriggered = false;

void IRAM_ATTR reset_button_change() {
    unsigned long now = millis();

    if (now - lastPressTime < DEBOUNCE_DELAY) {
        return;
    }
    lastPressTime = now;

    if (pressCount == 0) {
        firstPressTime = now;
        pressCount = 1;
    } else {
        if (now - firstPressTime <= RESET_TIME_WINDOW) {
            pressCount++;
        } else {
            firstPressTime = now;
            pressCount = 1;
        }
    }

    if (pressCount >= RESET_PRESS_COUNT) {
        xTimerStartFromISR(resetTimer, NULL);
        resetTriggered = true;
        pressCount = 0;
        firstPressTime = 0;
        lastPressTime = 0;
    } else if (pressCount >= SENSOR_DISABLE_COUNT) {
        sensorDisableTriggered = true;
    }
}

void disableAllSensors() {
    DBG_PRINTLN("Disabling all sensors...");
    localPrefs->putBool(preference_sensor_aht20_enabled, false);
    localPrefs->putBool(preference_sensor_bmp_enabled, false);
    localPrefs->putBool(preference_sensor_bme_enabled, false);
    localPrefs->putBool(preference_sensor_ds18x20_enabled, false);
    localPrefs->putBool(preference_sensor_dht22_enabled, false);
    localPrefs->putBool(preference_sensor_hcsr04_enabled, false);
    localPrefs->putBool(preference_sensor_hcsr501_enabled, false);
    localPrefs->putBool(preference_sensor_mq4_enabled, false);
    ESP.restart();
}

void resetPreferences() {
    xTimerStop(resetTimer, 0);
    DBG_PRINTLN("Resetting config...");
    prefHandler.resetPreferences();
}

// ============================================================================
// WiFi
// ============================================================================

static std::atomic<bool> configRestartPending{false};
static String apPolicy;
static bool apNeedsStation = false;
static bool apRunning = false;
static uint32_t apOfflineSince = 0;
static uint32_t apLastAttempt = 0;
static bool apAttempted = false;

static void updateAccessPoint() {
    if (apPolicy == "off") return;
    const uint32_t now = millis();
    const bool stationOnline = WiFi.isConnected() && WiFi.localIP() != IPAddress(0, 0, 0, 0);
    if (stationOnline) apOfflineSince = now;

    const bool shouldRun = apPolicy == "always" ||
        (apPolicy == "fallback" && (!apNeedsStation || (!stationOnline && now - apOfflineSince >= 30000)));
    if (shouldRun == apRunning) return;
    if (apAttempted && now - apLastAttempt < 1000) return;
    apAttempted = true;
    apLastAttempt = now;
    if (shouldRun) {
        String name = localPrefs->getString(preference_ap_ssid);
        if (!name.length()) name = prefHandler.getPreferencesCache()->hostname;
        String password = localPrefs->getString(preference_wifi_ap_password);
        if (password.length() < 8 || password.length() > 63) password = AP_PASSWD;
        apRunning = WiFi.softAP(name.c_str(), password.c_str(), 1, false, 4);
        if (apRunning) DBG_PRINTLN("WIFI AP enabled");
    } else if (WiFi.softAPdisconnect(true)) {
        apRunning = false;
        DBG_PRINTLN("WIFI AP disabled");
    }
}

void connectToWifi() {
    if (localPrefs->getString(preference_wifi_ssid) != "") {
        DBG_PRINTLN("Connecting to Wi-Fi...");
        // Multi-AP networks (same SSID on several APs): arduino-esp32 defaults to
        // WIFI_FAST_SCAN, which associates with the FIRST matching AP found and
        // stops - regardless of RSSI. The bridge then sticks to a far/weak AP and
        // re-attaches to the same BSSID after every reconnect. Scanning all
        // channels first makes WIFI_CONNECT_AP_BY_SIGNAL effective, so the
        // strongest AP wins. Costs a full scan at boot/reconnect only.
        if (localPrefs->getBool(preference_wifi_best_ap, true)) {
            WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
            WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
        } else {
            WiFi.setScanMethod(WIFI_FAST_SCAN);
        }
        WiFi.begin(localPrefs->getString(preference_wifi_ssid).c_str(), localPrefs->getString(preference_wifi_password).c_str(), 0, nullptr, true);
    } else {
        DBG_PRINTLN("No WiFi Client enabled");
    }
}

void WiFiEvent(WiFiEvent_t event) {
    String eventInfo = "No Info";

    switch (event) {
        case ARDUINO_EVENT_WIFI_READY:
            eventInfo = "WiFi interface ready"; break;
        case ARDUINO_EVENT_WIFI_SCAN_DONE:
            eventInfo = "Completed scan for access points"; break;
        case ARDUINO_EVENT_WIFI_STA_START:
            eventInfo = "WiFi client started"; break;
        case ARDUINO_EVENT_WIFI_STA_STOP:
            eventInfo = "WiFi clients stopped"; break;
        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            eventInfo = "Connected to access point"; break;
        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
            eventInfo = "Disconnected from WiFi access point";
            xTimerStop(mqttHandler.mqttReconnectTimer, 0);
            xTimerStart(wifiReconnectTimer, 0);
            break;
        case ARDUINO_EVENT_WIFI_STA_AUTHMODE_CHANGE:
            eventInfo = "Authentication mode of access point has changed"; break;
        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            eventInfo = "Obtained IP address";
            xTimerStop(wifiReconnectTimer, 0);
            xTimerStart(mqttHandler.mqttReconnectTimer, 0);
            break;
        case ARDUINO_EVENT_WIFI_STA_LOST_IP:
            eventInfo = "Lost IP address and IP address is reset to 0"; break;
        case ARDUINO_EVENT_WPS_ER_SUCCESS:
            eventInfo = "WiFi Protected Setup (WPS): succeeded in enrollee mode"; break;
        case ARDUINO_EVENT_WPS_ER_FAILED:
            eventInfo = "WiFi Protected Setup (WPS): failed in enrollee mode"; break;
        case ARDUINO_EVENT_WPS_ER_TIMEOUT:
            eventInfo = "WiFi Protected Setup (WPS): timeout in enrollee mode"; break;
        case ARDUINO_EVENT_WPS_ER_PIN:
            eventInfo = "WiFi Protected Setup (WPS): pin code in enrollee mode"; break;
        case ARDUINO_EVENT_WIFI_AP_START:
            eventInfo = "WiFi access point started"; break;
        case ARDUINO_EVENT_WIFI_AP_STOP:
            eventInfo = "WiFi access point  stopped"; break;
        case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
            eventInfo = "Client connected"; break;
        case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED:
            eventInfo = "Client disconnected"; break;
        case ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED:
            eventInfo = "Assigned IP address to client"; break;
        case ARDUINO_EVENT_WIFI_AP_PROBEREQRECVED:
            eventInfo = "Received probe request"; break;
        case ARDUINO_EVENT_WIFI_AP_GOT_IP6:
            eventInfo = "AP IPv6 is preferred"; break;
        case ARDUINO_EVENT_WIFI_STA_GOT_IP6:
            eventInfo = "STA IPv6 is preferred"; break;
        case ARDUINO_EVENT_ETH_GOT_IP6:
            eventInfo = "Ethernet IPv6 is preferred"; break;
        case ARDUINO_EVENT_ETH_START:
            eventInfo = "Ethernet started"; break;
        case ARDUINO_EVENT_ETH_STOP:
            eventInfo = "Ethernet stopped"; break;
        case ARDUINO_EVENT_ETH_CONNECTED:
            eventInfo = "Ethernet connected"; break;
        case ARDUINO_EVENT_ETH_DISCONNECTED:
            eventInfo = "Ethernet disconnected"; break;
        case ARDUINO_EVENT_ETH_GOT_IP:
            eventInfo = "Obtained IP address"; break;
        default: break;
    }
    DBG_PRINT("WIFI-Event: ");
    DBG_PRINTLN(eventInfo);
}

// ============================================================================
// Web Server Auth
// ============================================================================

bool requireAuth(AsyncWebServerRequest* request) {
    String webpass = localPrefs->getString(preference_www_password);
    if (webpass != "") {
        if (request->authenticate(WWW_USER, webpass.c_str())) return true;
        request->requestAuthentication();
        return false;
    } else {
        return true;
    }
}

// ============================================================================
// FreeRTOS Tasks
// ============================================================================

TaskHandle_t mqttTask;
TaskHandle_t sensorTask;
TaskHandle_t ioTask;

void mqttTaskFunc(void *parameter) {
    while (true) {
        mqttHandler.taskFunc();
        vTaskDelay(pdMS_TO_TICKS(READ_DELAY));
    }
}

// Send a single sensor value change via SSE to all connected WebUI clients
void sendSensorEvent(const char* key, const char* value) {
    char json[64];
    snprintf(json, sizeof(json), "{\"%s\":\"%s\"}", key, value);
    events.send(json, "sensor", millis());
}

// Send the full digital I/O state via SSE to all connected WebUI clients
void sendIoEvent() {
    JsonDocument doc;
    char json[128];
    ioManager.toJson(doc);
    serializeJson(doc, json);
    events.send(json, "io", millis());
}

// Debounce digital inputs, run their local action and push the new state out.
// Runs faster than the sensor task so a wall button feels instant.
void ioCheckTask(void *parameter) {
    while (true) {
        ioManager.poll();
        if (ioManager.hasChanged()) {
            ioManager.clearChanged();
            mqttHandler.publishIoState(true);
            sendIoEvent();
        }
        vTaskDelay(IO_POLL_INTERVAL_MS);
    }
}

void sensorCheckTask(void *parameter) {
    unsigned long lastFullPoll = 0;
    unsigned long fullPollInterval = localPrefs->getInt(preference_query_interval_sensors) * 1000;

    while (true) {
        // HC-SR501: poll every 500ms for immediate motion detection
        if (sensorManager.hasMotionSensor()) {
            sensorManager.pollHcsr501();
            if (sensorManager.hcsr501StateChanged()) {
                mqttHandler.publishMotionState(sensorManager.getHcsr501State());
                sensorManager.clearHcsr501Changed();
                sendSensorEvent("motion", sensorManager.getHcsr501State() ? "true" : "false");
            }
        }

        // All other sensors: poll at configured interval
        if (millis() - lastFullPoll >= fullPollInterval) {
            // Snapshot old values to detect changes
            SensorData oldData = sensorManager.data;
            sensorManager.poll();

            // Send SSE only for changed values
            for (int i = 0; i < SENSOR_FIELD_COUNT; i++) {
                if (!sensorManager.data.fields[i].active) continue;
                if (strcmp(sensorManager.data.fields[i].value, oldData.fields[i].value) != 0) {
                    char buf[32];
                    if (sensorManager.data.fields[i].unit[0] != '\0') {
                        strcpy(buf, sensorManager.data.fields[i].value);
                        strcat(buf, sensorManager.data.fields[i].unit);
                    } else {
                        strcpy(buf, sensorManager.data.fields[i].value);
                    }
                    sendSensorEvent(sensorManager.data.fields[i].key, buf);
                }
            }

            lastFullPoll = millis();
        }

        vTaskDelay(500);
    }
}

// ============================================================================
// Setup
// ============================================================================

void setup() {
    Serial.begin(9600);

    // Setup preferences (needed for RS485 pin config)
    prefHandler.initPreferences();
    localPrefs = prefHandler.getPreferences();

    // Setup modbus FIRST - master requires immediate response after power-on
    hoermannEngine->setup(localPrefs);

    // Everything below is non-critical and can init while ModBusTask runs on core 1
    #ifdef IS_HCP_BOARD
    pinMode(LED1, OUTPUT);
    digitalWrite(LED1, HIGH);
    #endif

    // Load debug flag from preferences
    debugEnabled = localPrefs->getBool(preference_debug_enabled, false);
    serialDebug.begin();

    // Reset button
    pinMode(RESET_PIN, INPUT);
    attachInterrupt(digitalPinToInterrupt(RESET_PIN), reset_button_change, FALLING);
    resetTimer = xTimerCreate(
        "resetTimer",
        pdMS_TO_TICKS(10),
        pdFALSE,
        (void*)0,
        reinterpret_cast<TimerCallbackFunction_t>(resetPreferences)
    );

    // Setup WiFi timers
    mqttHandler.mqttReconnectTimer = xTimerCreate("mqttTimer", pdMS_TO_TICKS(2000), pdFALSE, (void*)0,
        reinterpret_cast<TimerCallbackFunction_t>(+[](){ mqttHandler.connectToMqtt(); }));
    wifiReconnectTimer = xTimerCreate("wifiTimer", pdMS_TO_TICKS(2000), pdFALSE, (void*)0,
        reinterpret_cast<TimerCallbackFunction_t>(connectToWifi));

    WiFi.setHostname(prefHandler.getPreferencesCache()->hostname);
    WiFi.mode(WIFI_STA);
    apPolicy = localPrefs->getString(preference_ap_policy);
    if (!apPolicy.length()) {
        apPolicy = localPrefs->getBool(preference_wifi_ap_mode, AP_ACTIF) ? "always" : "off";
    }
    apNeedsStation = localPrefs->getString(preference_wifi_ssid).length() > 0;
    apOfflineSince = millis();
    updateAccessPoint();

    WiFi.onEvent(WiFiEvent);

    // Crash recovery: if last boot was a crash, disable all sensors immediately
    esp_reset_reason_t rstReason = esp_reset_reason();
    if (rstReason == ESP_RST_PANIC || rstReason == ESP_RST_INT_WDT ||
        rstReason == ESP_RST_TASK_WDT || rstReason == ESP_RST_WDT) {
        DBG_PRINTLN("Crash detected - disabling all sensors");
        disableAllSensors();  // sets all sen_*_en=false + restart
    }

    // Initialize enabled sensors before WiFi/MQTT to prevent race condition:
    // MQTT onConnect sends discovery, needs sensor status already set
    sensorManager.begin(localPrefs);

    // Digital I/O (In1/In2, Out1/Out2) - must be up before discovery is sent
    ioManager.begin(localPrefs);

    // Setup MQTT
    mqttHandler.begin(localPrefs, &prefHandler, &sensorManager, &ioManager);

    delay(1000);
    connectToWifi();

    // MQTT FreeRTOS task
    xTaskCreatePinnedToCore(
        mqttTaskFunc,
        "MqttTask",
        10000,
        NULL,
        configMAX_PRIORITIES - 3,
        &mqttTask,
        0);

    // Sensor polling task (only if any sensor is active)
    if (sensorManager.hasAnySensor()) {
        xTaskCreatePinnedToCore(
            sensorCheckTask,
            "SensorTask",
            10000,
            NULL,
            configMAX_PRIORITIES,
            &sensorTask,
            0);
    }

    // Digital I/O polling task (only if any channel is enabled)
    if (ioManager.hasAny()) {
        xTaskCreatePinnedToCore(
            ioCheckTask,
            "IoTask",
            4096,
            NULL,
            configMAX_PRIORITIES - 2,
            &ioTask,
            0);
    }

    // ========================================================================
    // HTTP Server Routes
    // ========================================================================

    auto sendAsset = [](AsyncWebServerRequest *request, const uint8_t *data, size_t size, const char *type) {
        if (!requireAuth(request)) return;
        auto response = request->beginResponse(200, type, data, size);
        response->addHeader("Content-Encoding", "deflate"); response->addHeader("Cache-Control", "no-store"); request->send(response);
    };
    server.on(AsyncURIMatcher::exact("/diagnostics.js"), HTTP_GET, [sendAsset](AsyncWebServerRequest *r) { sendAsset(r, diagnostics_js, sizeof(diagnostics_js), "application/javascript; charset=utf-8"); });
    server.on(AsyncURIMatcher::exact("/i18n.js"), HTTP_GET, [sendAsset](AsyncWebServerRequest *r) { sendAsset(r, i18n_js, sizeof(i18n_js), "application/javascript; charset=utf-8"); });
    server.on(AsyncURIMatcher::exact("/i18n/de.json"), HTTP_GET, [sendAsset](AsyncWebServerRequest *r) { sendAsset(r, language_de, sizeof(language_de), "application/json; charset=utf-8"); });
    server.on(AsyncURIMatcher::exact("/i18n/en.json"), HTTP_GET, [sendAsset](AsyncWebServerRequest *r) { sendAsset(r, language_en, sizeof(language_en), "application/json; charset=utf-8"); });
    server.on(AsyncURIMatcher::exact("/api/ui/language"), HTTP_GET, [](AsyncWebServerRequest *r) {
        if (!requireAuth(r)) return;
        JsonDocument d; d["language"] = localPrefs->getString("ui_lang", "de"); String payload; serializeJson(d, payload);
        auto response = r->beginResponse(200, "application/json", payload); response->addHeader("Cache-Control", "no-store"); r->send(response);
    });
    auto languageHandler = new AsyncCallbackJsonWebHandler(AsyncURIMatcher::exact("/api/ui/language"), [](AsyncWebServerRequest *r, JsonVariant &body) {
        if (!requireAuth(r)) return;
        String language = body["language"] | "";
        if (language != "de" && language != "en") { r->send(400, "text/plain", "Unsupported language"); return; }
        bool ok = localPrefs->putString("ui_lang", language) == language.length(); r->send(ok ? 200 : 500, "text/plain", ok ? "OK" : "Storage error");
    });
    languageHandler->setMethod(HTTP_POST); languageHandler->setMaxContentLength(128); server.addHandler(languageHandler);

    server.on(AsyncURIMatcher::exact("/api/debug/serial"), HTTP_GET, [](AsyncWebServerRequest *r) {
        if (!requireAuth(r)) return;
        uint32_t after = r->hasParam("after") ? strtoul(r->getParam("after")->value().c_str(), nullptr, 10) : 0;
        JsonDocument d; serialDebug.json(d, after);
        auto response = r->beginResponseStream("application/json"); response->addHeader("Cache-Control", "no-store"); serializeJson(d, *response); r->send(response);
    });
    server.on(AsyncURIMatcher::exact("/api/bus/log"), HTTP_GET, [](AsyncWebServerRequest *r) {
        if (!requireAuth(r)) return;
        uint32_t after = r->hasParam("after") ? strtoul(r->getParam("after")->value().c_str(), nullptr, 10) : 0;
        JsonDocument d; busLog.json(d, after); hoermannEngine->receiverStatus(d);
        auto response = r->beginResponseStream("application/json"); response->addHeader("Cache-Control", "no-store"); serializeJson(d, *response); r->send(response);
    });
    server.on(AsyncURIMatcher::exact("/api/bus/led-test"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        JsonDocument status;
        hoermannEngine->ledTestStatus(status);
        auto response = request->beginResponseStream("application/json");
        response->addHeader("Cache-Control", "no-store");
        serializeJson(status, *response);
        request->send(response);
    });
    auto ledTestHandler = new AsyncCallbackJsonWebHandler(AsyncURIMatcher::exact("/api/bus/led-test"),
        [](AsyncWebServerRequest *request, JsonVariant &body) {
        if (!requireAuth(request)) return;
        if (!body.is<JsonObject>() || body["isolated"] != true) {
            request->send(400, "text/plain", "A/B vor dem Test vom Torbus trennen.");
            return;
        }
        const String error = hoermannEngine->requestLedTest();
        if (error.length()) { request->send(409, "text/plain", error); return; }
        request->send(202, "text/plain", "LED-Test vorgemerkt.");
    });
    ledTestHandler->setMethod(HTTP_POST);
    ledTestHandler->setMaxContentLength(128);
    server.addHandler(ledTestHandler);

    wledFlows.begin(server, requireAuth, [](JsonDocument &root) {
        root["doorstate"] = hoermannEngine->state->translatedState;
        root["valid"] = hoermannEngine->state->valid && hoermannEngine->state->responseAge() >= 0 && hoermannEngine->state->responseAge() < 3;
        root["busResponseAge"] = hoermannEngine->state->responseAge();
        root["currentPosition"] = int(hoermannEngine->state->currentPosition * 100);
        root["light"] = hoermannEngine->state->lightOn;
        JsonObject sensors = root["sensors"].to<JsonObject>(); sensorManager.toStatusJson(sensors);
        JsonObject io = root["io"].to<JsonObject>(); ioManager.toStatusJson(io);
    });
    hoermannEngine->state->stateListener = [](uint8_t state) { wledFlows.captureDoorState(state); };
    server.on(AsyncURIMatcher::exact("/flows"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        auto response = request->beginResponse(200, "text/html; charset=utf-8", flows_html, sizeof(flows_html));
        response->addHeader("Content-Encoding", "deflate"); response->addHeader("Cache-Control", "no-store"); request->send(response);
    });
    server.on(AsyncURIMatcher::exact("/"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        AsyncWebServerResponse *response = request->beginResponse(200, "text/html", index_html, sizeof(index_html));
        response->addHeader("Content-Encoding", "deflate");
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    server.on(AsyncURIMatcher::exact("/status"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument root;
        root["doorstate"] = hoermannEngine->state->translatedState;
        root["valid"] = hoermannEngine->state->valid && hoermannEngine->state->responseAge() >= 0 && hoermannEngine->state->responseAge() < 3;
        root["targetPosition"] = (int)(hoermannEngine->state->targetPosition * 100);
        root["currentPosition"] = (int)(hoermannEngine->state->currentPosition * 100);
        root["light"] = hoermannEngine->state->lightOn;
        root["state"] = hoermannEngine->state->state;
        root["busResponseAge"] = hoermannEngine->state->responseAge();
        root["lastModbusRespone"] = hoermannEngine->state->lastModbusRespone;
        hoermannEngine->receiverStatus(root);
        root["swversion"] = HA_VERSION;
        root["sensorError"] = sensorManager.getLastError();
        wledFlows.addOverviewTime(root);

        JsonObject sensors = root["sensors"].to<JsonObject>();
        sensorManager.toStatusJson(sensors);
        JsonObject sensorStatus = root["sensor_status"].to<JsonObject>();
        sensorManager.toDetectionJson(sensorStatus);

        if (ioManager.hasAny()) {
            JsonObject io = root["io"].to<JsonObject>();
            ioManager.toStatusJson(io);
        }

        root["lastCommandTopic"] = mqttHandler.lastCommandTopic;
        root["lastCommandPayload"] = mqttHandler.lastCommandPayload;
        serializeJson(root, *response);
        request->send(response);
    });

    server.on(AsyncURIMatcher::exact("/statush"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        response->print(hoermannEngine->state->toStatusJson());
        request->send(response);
    });

    server.on(AsyncURIMatcher::exact("/command"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        if (request->hasParam("action")) {
            int actionid = request->getParam("action")->value().toInt();
            switch (actionid) {
                case 0: hoermannEngine->closeDoor(); break;
                case 1: hoermannEngine->openDoor(); break;
                case 2: hoermannEngine->stopDoor(); break;
                case 3: hoermannEngine->ventilationPositionDoor(); break;
                case 4: hoermannEngine->halfPositionDoor(); break;
                case 5: hoermannEngine->toogleLight(); break;
                case 6:
                    DBG_PRINTLN("restart...");
                    mqttHandler.setWill();
                    ESP.restart();
                    break;
                case 7:
                    if (request->hasParam("position"))
                        hoermannEngine->setPosition(request->getParam("position")->value().toInt());
                    break;
                case 8: hoermannEngine->toogleDoor(); break;
                default: break;
            }
        }
        request->send(200, "text/plain", "OK");
    });

    server.on(AsyncURIMatcher::exact("/sysinfo"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        DBG_PRINTLN("GET SYSINFO");
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument root;
        root["freemem"] = ESP.getFreeHeap();
        root["hostname"] = WiFi.getHostname();
        root["ip"] = WiFi.localIP().toString();
        root["wifistatus"] = WiFi.status();
        // Only meaningful while associated - reports 0 otherwise
        root["rssi"] = WiFi.isConnected() ? WiFi.RSSI() : 0;
        root["mqttstatus"] = mqttHandler.getClient().connected();
        root["restart_reason"] = esp_reset_reason();
        root["swversion"] = HA_VERSION;
        root["sensorError"] = sensorManager.getLastError();
        #ifdef BUILD_ENV
        root["buildenv"] = BUILD_ENV;
        #else
        root["buildenv"] = "unknown";
        #endif
        JsonObject sensors = root["sensors"].to<JsonObject>();
        sensorManager.toDetectionJson(sensors);
        JsonObject io = root["io"].to<JsonObject>();
        ioManager.toDetectionJson(io);
        serializeJson(root, *response);
        request->send(response);
    });

    // Digital outputs: /io?output=1&state=on|off|toggle
    server.on(AsyncURIMatcher::exact("/io"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        if (!request->hasParam("output") || !request->hasParam("state")) {
            request->send(400, "text/plain", "output and state required");
            return;
        }
        int idx = request->getParam("output")->value().toInt() - 1;
        String state = request->getParam("state")->value();
        bool ok = (state == "toggle") ? ioManager.toggleOutput(idx)
                                      : ioManager.setOutput(idx, state == "on" || state == "1" || state == "true");
        if (!ok) {
            request->send(404, "text/plain", "output not enabled");
            return;
        }
        request->send(200, "text/plain", "OK");
    });

    server.on(AsyncURIMatcher::exact("/config"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        DBG_PRINTLN("GET CONFIG");
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument conf;
        prefHandler.getConf(conf);
        serializeJson(conf, *response);
        request->send(response);
    });

    auto configHandler = new AsyncCallbackJsonWebHandler(AsyncURIMatcher::exact("/config"),
        [](AsyncWebServerRequest *request, JsonVariant &body) {
        if (!requireAuth(request)) return;
        if (!body.is<JsonObject>()) {
            request->send(400, "text/plain", "Invalid configuration");
            return;
        }
        JsonDocument doc;
        doc.set(body);
        if (!doc[preference_gd_id].isNull() && !doc[preference_ap_policy].isNull()) {
            const String mode = doc[preference_ap_policy].as<String>();
            const String name = doc[preference_ap_ssid] | "";
            const String password = doc[preference_wifi_ap_password] | "*";
            const String station = doc[preference_wifi_ssid] | "";
            if ((mode != "fallback" && mode != "off" && mode != "always") ||
                name.length() > 32 || (password != "*" && (password.length() < 8 || password.length() > 63)) ||
                (mode == "off" && !station.length())) {
                request->send(400, "text/plain", "Invalid hotspot settings");
                return;
            }
        }
        prefHandler.saveConf(doc);
        request->send(200, "text/plain", "OK");
        configRestartPending.store(true);
    });
    configHandler->setMethod(HTTP_POST);
    configHandler->setMaxContentLength(4096);
    server.addHandler(configHandler);

    server.on(AsyncURIMatcher::exact("/reset"), HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireAuth(request)) return;
        DBG_PRINTLN("GET reset");
        AsyncResponseStream *response = request->beginResponseStream("application/json");
        JsonDocument root;
        root["reset"] = "OK";
        serializeJson(root, *response);
        request->send(response);
        prefHandler.resetPreferences();
    });

    ElegantOTA.begin(&server);
    ElegantOTA.setAutoReboot(true);
    ElegantOTA.setAuth(OTA_USERNAME, OTA_PASSWD);

    server.addHandler(&events);
    server.begin();
    #ifdef IS_HCP_BOARD
    digitalWrite(LED1, LOW);
    #endif
}

// ============================================================================
// Main Loop
// ============================================================================

void loop() {
    ElegantOTA.loop();
    updateAccessPoint();
    if (configRestartPending.exchange(false)) {
        delay(500);
        ESP.restart();
    }

    if (sensorDisableTriggered) {
        sensorDisableTriggered = false;
        #ifdef IS_HCP_BOARD
        for (int i = 0; i < 6; i++) {
            digitalWrite(LED1, !digitalRead(LED1));
            delay(150);
        }
        #endif
        disableAllSensors();
    }

    if (resetTriggered) {
        resetTriggered = false;
        #ifdef IS_HCP_BOARD
        for (int i = 0; i < 10; i++) {
            digitalWrite(LED1, !digitalRead(LED1));
            delay(100);
        }
        #endif
    }
}
