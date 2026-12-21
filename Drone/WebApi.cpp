#include "WebApi.h"
#include <WiFi.h>

static WebServer* httpServer = nullptr;
static DroneConfig* config = nullptr;

extern bool g_cameraReady;

static void handleRoot() {
    httpServer->send_P(200, "text/html; charset=utf-8", CONTROL_PAGE);
}


static void handleApiCfg() {
    DroneConfig tmp;
    loadSettingsFromNvs(tmp);
    httpServer->send(200, "application/json", buildConfigJson(tmp));
}



static void reconnectWifiIfNeeded(const char* prevSsid, bool passUpdated, bool passCleared) {
    bool ssidChanged = strcmp(prevSsid, config->wifiSsid) != 0;
    bool passChanged = passUpdated || passCleared;
    if (!ssidChanged && !passChanged)
        return;
    WiFi.disconnect(true, false);
    delay(150);
    WiFi.mode(WIFI_STA);
    WiFi.begin(config->wifiSsid, config->wifiPass);
}



static void handleSettingsSave() {
    if (!httpServer->hasArg("ssid")) {
        httpServer->send(400, "text/plain", "missing ssid");
        return;
    }

    char prevSsid[33];
    strncpy(prevSsid, config->wifiSsid, sizeof(prevSsid));
    prevSsid[sizeof(prevSsid) - 1] = 0;

    // Capture old hardware-mapping values so we can tell the user if a restart is needed.
    const int omfl  = config->pinMotorFL, omfr  = config->pinMotorFR,
              ombl  = config->pinMotorBL, ombr  = config->pinMotorBR;
    const int opwmf = config->pwmFrequency, opwmr = (int)config->pwmResolutionBits;
    const int osda  = config->wireSda,      oscl  = config->wireScl;

    Preferences prefs;
    if (!prefs.begin("dronecfg", false)) {
        httpServer->send(500, "text/plain", "NVS open failed");
        return;
    }

    // ── Wi-Fi: comm-owned, safe to write live config ─────────
    String newSsid = httpServer->arg("ssid");
    newSsid.trim();
    if (newSsid.length() == 0) {
        prefs.end();
        httpServer->send(400, "text/plain", "SSID cannot be empty");
        return;
    }
    if (newSsid.length() > 32) newSsid = newSsid.substring(0, 32);
    prefs.putString("ssid", newSsid);
    strncpy(config->wifiSsid, newSsid.c_str(), sizeof(config->wifiSsid) - 1);
    config->wifiSsid[sizeof(config->wifiSsid) - 1] = 0;

    bool passUpdated = false;
    bool passCleared = false;
    if (httpServer->hasArg("clear_pw") && httpServer->arg("clear_pw") == "1") {
        prefs.putString("pass", "");
        config->wifiPass[0] = 0;
        passCleared = true;
    } else if (httpServer->hasArg("password") && httpServer->arg("password").length() > 0) {
        String np = httpServer->arg("password");
        if (np.length() > 64) np = np.substring(0, 64);
        prefs.putString("pass", np);
        strncpy(config->wifiPass, np.c_str(), sizeof(config->wifiPass) - 1);
        config->wifiPass[sizeof(config->wifiPass) - 1] = 0;
        passUpdated = true;
    }

    // ── Everything else: NVS only, no live config writes ─────
    int mfl = clampPin(httpServer->arg("mfl").toInt());
    int mfr = clampPin(httpServer->arg("mfr").toInt());
    int mbl = clampPin(httpServer->arg("mbl").toInt());
    int mbr = clampPin(httpServer->arg("mbr").toInt());
    prefs.putInt("mfl", mfl);
    prefs.putInt("mfr", mfr);
    prefs.putInt("mbl", mbl);
    prefs.putInt("mbr", mbr);

    int pwmf = constrain(httpServer->arg("pwmf").toInt(), 1000, 200000);
    int pwmr = constrain(httpServer->arg("pwmr").toInt(), 8, 13);
    prefs.putInt("pwmf", pwmf);
    prefs.putInt("pwmr", pwmr);

    int sda = clampPin(httpServer->arg("sda").toInt());
    int scl = clampPin(httpServer->arg("scl").toInt());
    prefs.putInt("sda", sda);
    prefs.putInt("scl", scl);

    prefs.putFloat("beta",    constrain(httpServer->arg("beta").toFloat(),    0.01f, 1.0f));
    prefs.putFloat("maxtilt", constrain(httpServer->arg("maxtilt").toFloat(), 5.0f, 55.0f));
    prefs.putFloat("maxyaw",  constrain(httpServer->arg("maxyaw").toFloat(),  30.0f, 360.0f));

    prefs.putFloat("kpr", constrain(httpServer->arg("kpr").toFloat(), 0.0f, 20.0f));
    prefs.putFloat("kir", constrain(httpServer->arg("kir").toFloat(), 0.0f, 5.0f));
    prefs.putFloat("kdr", constrain(httpServer->arg("kdr").toFloat(), 0.0f, 20.0f));
    prefs.putFloat("kpp", constrain(httpServer->arg("kpp").toFloat(), 0.0f, 20.0f));
    prefs.putFloat("kip", constrain(httpServer->arg("kip").toFloat(), 0.0f, 5.0f));
    prefs.putFloat("kdp", constrain(httpServer->arg("kdp").toFloat(), 0.0f, 20.0f));
    prefs.putFloat("kpy", constrain(httpServer->arg("kpy").toFloat(), 0.0f, 20.0f));
    prefs.putFloat("kiy", constrain(httpServer->arg("kiy").toFloat(), 0.0f, 5.0f));
    prefs.putFloat("kdy", constrain(httpServer->arg("kdy").toFloat(), 0.0f, 20.0f));

    prefs.putBool("piden", httpServer->arg("piden").toInt() != 0);

    float idle   = constrain(httpServer->arg("idle").toFloat(),   0.0f, MAX_IDLE_THR_PCT);
    float minthr = constrain(httpServer->arg("minthr").toFloat(), 0.0f, 40.0f);
    float maxthr = constrain(httpServer->arg("maxthr").toFloat(), 40.0f, 100.0f);
    if (maxthr < minthr) maxthr = minthr;
    float armthr = constrain(httpServer->arg("armthr").toFloat(), 0.0f, 20.0f);
    float armang = constrain(httpServer->arg("armang").toFloat(), 5.0f, 45.0f);
    prefs.putFloat("idle",   idle);
    prefs.putFloat("minthr", minthr);
    prefs.putFloat("maxthr", maxthr);
    prefs.putFloat("armthr", armthr);
    prefs.putFloat("armang", armang);

    int yawsign = httpServer->arg("yawsign").toInt() < 0 ? -1 : 1;
    prefs.putInt("yawsign", yawsign);
    prefs.putInt("fstime", constrain(httpServer->arg("fstime").toInt(), 100, 5000));
    prefs.putInt("fsdis",  constrain(httpServer->arg("fsdis").toInt(),  100, 10000));
    prefs.end();

    // ── Tell controlTask to reload its live config ───────────
    Command reload{ Cmd::ReloadConfig, 0, 0, 0, 0, 0 };
    xQueueSend(g_cmdQueue, &reload, 0);

    // ── Wi-Fi reconnect if SSID/password changed ─────────────
    reconnectWifiIfNeeded(prevSsid, passUpdated, passCleared);

    String msg = "Saved.";
    if (mfl != omfl || mfr != omfr || mbl != ombl || mbr != ombr ||
        pwmf != opwmf || pwmr != opwmr || sda != osda || scl != oscl) {
        msg += " Restart the board for motor pins, PWM frequency/resolution, or I2C pins to take effect.";
    }
    httpServer->send(200, "text/plain", msg);
}

static void handleRestart() {
    httpServer->send(200, "text/plain", "Restarting...");
    delay(50);
    httpServer->client().stop();
    delay(100);
    ESP.restart();
}




static void handleWS(uint8_t num, uint8_t* payload, size_t len) {
    String msg((char*)payload, len);   // ← fixes the NUL-termination bug

    auto push = [&](Cmd t, float a=0, float b=0, float c=0, float d=0) {
        Command cmd{ t, a, b, c, d, num };
        xQueueSend(g_cmdQueue, &cmd, 0);   // non-blocking; drop if full
    };

    if (msg == "ARM")       { push(Cmd::Arm); return; }
    if (msg == "DISARM")    { push(Cmd::Disarm); return; }
    if (msg == "ESTOP")     { push(Cmd::Estop); return; }
    if (msg == "CALIBRATE")   { push(Cmd::Calibrate); return; }
    if (msg == "CALIBRATE_F") { push(Cmd::CalibrateFlight); return; }

    if (msg.startsWith("JOY:")) {
        msg.remove(0, 4);
        int a = msg.indexOf(','), b = msg.indexOf(',', a+1), c = msg.indexOf(',', b+1);
        if (a < 0 || b < 0 || c < 0) return;
        push(Cmd::Joy,
             constrain(msg.substring(0, a).toFloat(),    -1.0f, 1.0f),  // yaw
             constrain(msg.substring(a+1, b).toFloat(),  -1.0f, 1.0f),  // thr
             constrain(msg.substring(b+1, c).toFloat(),  -1.0f, 1.0f),  // roll
             constrain(msg.substring(c+1).toFloat(),     -1.0f, 1.0f)); // pitch
        return;
    }

    if (msg.startsWith("PID:")) {
        msg.remove(0, 4);
        int a = msg.indexOf(','), b = msg.indexOf(',', a+1);
        if (a < 0 || b < 0) return;
        push(Cmd::PidSet,
             msg.substring(0, a).toFloat(),
             msg.substring(a+1, b).toFloat(),
             msg.substring(b+1).toFloat());
        return;
    }

    if (msg.startsWith("USE_PID:")) {
        String tail = msg.substring(8); tail.trim();
        push(Cmd::PidEnable, tail.toInt() != 0 ? 1.0f : 0.0f);
        return;
    }

    if (msg.startsWith("IDLE:")) {
        push(Cmd::IdleSet, msg.substring(5).toFloat());
        return;
    }


    if (msg.startsWith("CAM:")) {
        msg.remove(0, 4);
        int eq = msg.indexOf('=');
        if (eq < 0) return;
        String key = msg.substring(0, eq);
        int val = msg.substring(eq + 1).toInt();
        if      (key == "size")       push(Cmd::CamSize,      val);
        else if (key == "quality")    push(Cmd::CamQuality,   val);
        else if (key == "brightness") push(Cmd::CamBright,    val);
        else if (key == "contrast")   push(Cmd::CamContrast,  val);
        else if (key == "saturation") push(Cmd::CamSat,       val);
        else if (key == "vflip")      push(Cmd::CamVFlip,     val);
        else if (key == "hmirror")    push(Cmd::CamHMirror,   val);
        return;
    }


    if (msg.startsWith("MOTORS:")) {
        msg.remove(0, 8);
        int a = msg.indexOf(','), b = msg.indexOf(',', a+1), c = msg.indexOf(',', b+1);
        if (a < 0 || b < 0 || c < 0) return;
        push(Cmd::MotorTest,
             msg.substring(0, a).toInt(),
             msg.substring(a+1, b).toInt(),
             msg.substring(b+1, c).toInt(),
             msg.substring(c+1).toInt());
        return;
    }
}


static void onWsEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t len) {
    if (type == WStype_TEXT)
        handleWS(num, payload, len);
}

void initWebApi(WebServer& server, WebSocketsServer& ws, DroneConfig& cfg) {
    httpServer = &server;
    config = &cfg;
   

    server.on("/", handleRoot);
    server.on("/api/cfg", HTTP_GET, handleApiCfg);
    server.on("/settings", HTTP_POST, handleSettingsSave);
    server.on("/restart", HTTP_POST, handleRestart);
    server.begin();

    ws.begin();
    ws.onEvent(onWsEvent);
}

void sendTelemetry(WebSocketsServer& ws) {
    TelemSnapshot s;
    portENTER_CRITICAL(&g_snapMux);
    s = g_telemSnap;
    portEXIT_CRITICAL(&g_snapMux);

    String json = "{";
    json += "\"type\":\"telem\",";
    json += "\"ax\":" + String(s.roll, 2) + ",";
    json += "\"ay\":" + String(s.pitch, 2) + ",";
    json += "\"az\":" + String(s.yaw, 2) + ",";
    json += "\"m1\":" + String(s.m[0]) + ",";
    json += "\"m2\":" + String(s.m[1]) + ",";
    json += "\"m3\":" + String(s.m[2]) + ",";
    json += "\"m4\":" + String(s.m[3]) + ",";
    json += "\"pwmMax\":" + String(s.pwmMax) + ",";
    json += "\"arm\":" + String(s.armed ? 1 : 0) + ",";
    json += "\"failsafe\":" + String(s.failsafe ? 1 : 0) + ",";
    json += "\"armReason\":\"" + String(s.armReason) + "\",";
    json += "\"linkAge\":" + String(s.linkAge) + ",";
    json += "\"cal\":" + String(s.calibrated ? 1 : 0) + ",";
    json += "\"calF\":" + String(s.calF ? 1 : 0) + ",";
    json += "\"kp\":" + String(s.kp, 2) + ",";
    json += "\"ki\":" + String(s.ki, 2) + ",";
    json += "\"kd\":" + String(s.kd, 2) + ",";
    json += "\"pidEn\":" + String(s.pidEnabled ? 1 : 0) + ",";
    json += "\"idlePct\":" + String(s.idlePct, 1) + ",";
    json += "\"loopHz\":" + String(s.loopHz, 1) + ",";
    json += "\"pkt\":" + String(s.pkt) + ",";
    json += "\"pktMiss\":" + String(s.pktMiss) + ",";
    json += "\"camReady\":" + String(g_cameraReady ? 1 : 0) + ",";
    json += "\"rssi\":" + String(WiFi.RSSI());
    json += "}";
    ws.broadcastTXT(json);
}
