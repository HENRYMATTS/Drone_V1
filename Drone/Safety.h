#ifndef DRONE_SAFETY_H
#define DRONE_SAFETY_H

#include <Arduino.h>
#include "Config.h"
#include "ImuMpu6050.h"

struct ControlInput {
    float yaw;
    float pitch;
    float roll;
    float throttle;
    unsigned long lastPacketMs;
    unsigned long packetCount;
    unsigned long packetGapMisses;
};

struct SafetyState {
    bool armed;
    bool failsafeActive;
    bool flightCalDone; 
    char armBlockedReason[40];
    unsigned long failsafeStartMs;
    unsigned long lastMissTickMs;
};

void initSafety(SafetyState& safety);
void resetControlInput(ControlInput& input);
float throttlePercent(const ControlInput& input);
bool tryArm(SafetyState& safety, const DroneConfig& cfg, const ImuState& imu, const ControlInput& input);
void disarm(SafetyState& safety);
void emergencyStop(SafetyState& safety, ControlInput& input);
void updateFailsafe(SafetyState& safety, const DroneConfig& cfg, ControlInput& input);
unsigned long linkAgeMs(const ControlInput& input);


// ─── Cross-task messaging (comm core 0 ↔ flight core 1) ──────────
enum class Cmd : uint8_t {
    Joy, Arm, Disarm, Estop,
    Calibrate, CalibrateFlight,
    PidSet, PidEnable, IdleSet,
    MotorTest, ReloadConfig,
    CamSize, CamQuality,  
    CamBright, CamContrast, CamSat, CamVFlip, CamHMirror
};

struct Command {
    Cmd     type;
    float   a, b, c, d;   // generic payload (meaning depends on type)
    uint8_t num;          // WS client num for replies
};

struct TelemSnapshot {
    float    roll, pitch, yaw;
    uint32_t m[4];
    bool     armed, failsafe, calibrated, pidEnabled;
    float    kp, ki, kd, loopHz, idlePct;
    uint32_t pkt, pktMiss, pwmMax, linkAge;
    char     armReason[40];
    bool     calF;   
};

struct CalReply {
    bool    pending;
    bool    ok;
    bool    isFlight;
    uint8_t num;
};

extern QueueHandle_t  g_cmdQueue;
extern TelemSnapshot  g_telemSnap;
extern portMUX_TYPE   g_snapMux;
extern CalReply       g_calReply;
extern portMUX_TYPE   g_calReplyMux;

#endif
