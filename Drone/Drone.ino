#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <ESPmDNS.h>
#include "Config.h"
#include "FlightController.h"
#include "ImuMpu6050.h"
#include "Motors.h"
#include "Safety.h"
#include "WebApi.h"
#include "Camera.h"

WebServer        server(80);
WebSocketsServer ws = WebSocketsServer(81);

DroneConfig  config;
ImuState     imu;
ControlInput input;
SafetyState  safety;
MotorState   motors;
FlightState  flight;

bool          g_cameraReady     = false;
unsigned long lastTelem         = 0;
TaskHandle_t  controlTaskHandle = nullptr;



// globals exposed via Safety.h
QueueHandle_t  g_cmdQueue = nullptr;
TelemSnapshot  g_telemSnap = {};
portMUX_TYPE   g_snapMux   = portMUX_INITIALIZER_UNLOCKED;
CalReply       g_calReply  = {};
portMUX_TYPE   g_calReplyMux = portMUX_INITIALIZER_UNLOCKED;


static const char* AP_SSID = "ESP32-Drone";
static const char* AP_PASS = "12345678";

static void connectWiFiWithFallback() {
    WiFi.mode(WIFI_STA);
    WiFi.begin(config.wifiSsid, config.wifiPass);

    Serial.printf("Connecting to '%s'", config.wifiSsid);
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
        delay(300);
        Serial.print(".");
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("\nSTA connected. IP: %s\n",
                      WiFi.localIP().toString().c_str());
        if (MDNS.begin("drone")) {
            MDNS.addService("http", "tcp", 80);
            Serial.println("mDNS: http://drone.local/");
        } else {
            Serial.println("mDNS: failed to start");
        }
        return;
    }

    Serial.println("\nSTA connect failed. Starting AP fallback.");
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.printf("AP started. SSID: %s  IP: %s\n",
                  AP_SSID, WiFi.softAPIP().toString().c_str());
    Serial.println("AP mode: open http://192.168.4.1/ in your browser");
}



// ─── Core 1: flight loop (owns Wire, LEDC, imu, flight, motors) ──
static void controlTask(void* /*param*/) {
    TickType_t lastWake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(1);
    unsigned long lastPublish = 0;

    while (true) {
        if (micros() - imu.lastUpdateUs >= 1000) {
            unsigned long nowUs = micros();
            float dt = (imu.lastUpdateUs == 0)
                       ? 0.001f
                       : (nowUs - imu.lastUpdateUs) / 1000000.0f;
            readIMU(imu, config, dt);
        }

        if (micros() - flight.lastControlUs >= CONTROL_PERIOD_US) {
            unsigned long nowUs = micros();
            float dt = (flight.lastControlUs == 0)
                       ? (CONTROL_PERIOD_US / 1000000.0f)
                       : (nowUs - flight.lastControlUs) / 1000000.0f;
            flight.lastControlUs = nowUs;
            if (dt > 0) flight.loopHz = 1.0f / dt;
            updateFlightControl(config, imu, input, safety, motors, flight, dt);
        }

        if (millis() - lastPublish > 50) {
            lastPublish = millis();
            TelemSnapshot s;
            s.roll = imu.roll;   s.pitch = imu.pitch;   s.yaw = imu.yaw;
            for (int i = 0; i < 4; i++) s.m[i] = motors.value[i];
            s.armed       = safety.armed;
            s.failsafe    = safety.failsafeActive;
            s.calibrated  = imu.calibrated;
            s.calF        = safety.flightCalDone;
            s.pidEnabled  = config.pidEnabled;
            s.kp          = config.kpRoll;
            s.ki          = config.kiRoll;
            s.kd          = config.kdRoll;
            s.loopHz      = flight.loopHz;
            s.idlePct     = config.idleThrPct;
            s.pkt         = input.packetCount;
            s.pktMiss     = input.packetGapMisses;
            s.pwmMax      = pwmMaxValue(config);
            s.linkAge     = linkAgeMs(input);
            strncpy(s.armReason, safety.armBlockedReason, sizeof(s.armReason) - 1);
            s.armReason[sizeof(s.armReason) - 1] = 0;
            portENTER_CRITICAL(&g_snapMux);
            g_telemSnap = s;
            portEXIT_CRITICAL(&g_snapMux);
        }

        vTaskDelayUntil(&lastWake, period);
    }
}



// ─── Core 0: comm task (owns HTTP, WS, WiFi, telemetry) ──────────
static void commTask(void* /*param*/) {
    unsigned long lastTelem = 0;

    while (true) {
        server.handleClient();
        ws.loop();

        // forward calibration replies back to WS clients
        CalReply r;
        portENTER_CRITICAL(&g_calReplyMux);
        r = g_calReply;
        g_calReply.pending = false;
        portEXIT_CRITICAL(&g_calReplyMux);
        if (r.pending) {
            if (r.isFlight)
                ws.sendTXT(r.num, r.ok ? "{\"type\":\"calF\",\"ok\":1}" : "{\"type\":\"calF\",\"ok\":0}");
            else
                ws.sendTXT(r.num, r.ok ? "{\"type\":\"cal\",\"ok\":1}"  : "{\"type\":\"cal\",\"ok\":0}");
        }

        if (millis() - lastTelem > 50) {
            lastTelem = millis();
            sendTelemetry(ws);
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}



void setup() {
    // Serial.begin(115200);
    delay(300);
    Serial.println("\n── Drone booting ──");   
    loadSettingsFromNvs(config);
    resetControlInput(input);
    initSafety(safety);
    resetFlightController(flight);
    initMotors(config);
    stopMotors(config, motors);
    initIMU(config);
    calibrateIMU(imu);
    g_cameraReady = initCamera();
    connectWiFiWithFallback();

    g_cmdQueue = xQueueCreate(16, sizeof(Command));

    initWebApi(server, ws, config);

    if (g_cameraReady && (WiFi.status() == WL_CONNECTED || WiFi.getMode() == WIFI_MODE_AP))
        startStreamServer();

    xTaskCreatePinnedToCore(controlTask, "control", 4096, nullptr, 5, &controlTaskHandle, 1);
    xTaskCreatePinnedToCore(commTask,    "comm",    6144, nullptr, 3, nullptr,           0);

    Serial.println("── Boot complete ──");
}


void loop() {
    vTaskDelete(nullptr);
}
