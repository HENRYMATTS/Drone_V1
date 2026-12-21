#include "FlightController.h"
#include "Camera.h"

static const unsigned long MOTOR_TEST_HOLD_MS = 800;
// static const float STICK_ROLL_PWM = 0.0f;//70.0f;
// static const float STICK_PITCH_PWM = 0//70.0f;

static const float STICK_ROLL_PWM  = 0.0f;
static const float STICK_PITCH_PWM = 0.0f;



static void drainCommands(DroneConfig& cfg, ImuState& imu, ControlInput& input,
                          SafetyState& safety, MotorState& motors, FlightState& flight) {
    Command c;
    while (xQueueReceive(g_cmdQueue, &c, 0) == pdTRUE) {
        switch (c.type) {
        case Cmd::Joy:
            input.yaw      = c.a;
            input.throttle = c.b;
            input.roll     = c.c;
            input.pitch    = c.d;
            input.lastPacketMs = millis();
            input.packetCount++;
            break;

        case Cmd::Arm:
            if (tryArm(safety, cfg, imu, input)) motors.motorTestOverride = false;
            break;

        case Cmd::Disarm:
            disarm(safety);
            motors.motorTestOverride = false;
            stopMotors(cfg, motors);
            resetFlightController(flight);
            break;

        case Cmd::Estop:
            emergencyStop(safety, input);
            motors.motorTestOverride = false;
            resetFlightController(flight);
            stopMotors(cfg, motors);
            break;

        case Cmd::Calibrate:
        case Cmd::CalibrateFlight: {
            disarm(safety);
            motors.motorTestOverride = false;
            resetControlInput(input);
            resetFlightController(flight);
            stopMotors(cfg, motors);
            bool ok = calibrateIMU(imu);
            if (c.type == Cmd::CalibrateFlight) safety.flightCalDone = ok;
            portENTER_CRITICAL(&g_calReplyMux);
            g_calReply = { true, ok, c.type == Cmd::CalibrateFlight, c.num };
            portEXIT_CRITICAL(&g_calReplyMux);
            break;
        }

        case Cmd::PidSet:
            if (isfinite(c.a) && isfinite(c.b) && isfinite(c.c)) {
                cfg.kpRoll  = cfg.kpPitch = constrain(c.a, 0.0f, 20.0f);
                cfg.kiRoll  = cfg.kiPitch = constrain(c.b, 0.0f,  5.0f);
                cfg.kdRoll  = cfg.kdPitch = constrain(c.c, 0.0f, 20.0f);
            }
            break;

        case Cmd::PidEnable:
            cfg.pidEnabled = (c.a != 0.0f);
            if (!cfg.pidEnabled) flight.iRoll = flight.iPitch = flight.iYaw = 0.0f;
            break;

        case Cmd::IdleSet:
            if (isfinite(c.a)) cfg.idleThrPct = constrain(c.a, 0.0f, MAX_IDLE_THR_PCT);
            break;


        case Cmd::CamSize:
            setCameraFrameSize((framesize_t)(int)c.a);
            break;
        case Cmd::CamQuality:
            setCameraQuality((int)c.a);
            break;

        case Cmd::MotorTest: {
            uint32_t maxPwm = pwmMaxValue(cfg);
            uint32_t m1 = constrain((int)c.a, 0, (int)maxPwm);
            uint32_t m2 = constrain((int)c.b, 0, (int)maxPwm);
            uint32_t m3 = constrain((int)c.c, 0, (int)maxPwm);
            uint32_t m4 = constrain((int)c.d, 0, (int)maxPwm);
            motors.motorTestOverride = !safety.armed;
            motors.lastMotorTestMs = millis();
            writeMotorsRaw(cfg, motors, m1, m2, m3, m4);
            break;
        }

        case Cmd::ReloadConfig: loadSettingsFromNvs(cfg);       break;
        case Cmd::CamBright:   setCameraBrightness((int)c.a);   break;
        case Cmd::CamContrast: setCameraContrast((int)c.a);     break;
        case Cmd::CamSat:      setCameraSaturation((int)c.a);   break;
        case Cmd::CamVFlip:    setCameraVFlip(c.a != 0.0f);     break;
        case Cmd::CamHMirror:  setCameraHMirror(c.a != 0.0f);   break;
            
        }


    }
}





static uint32_t controlToPwm(const DroneConfig& cfg, float value) {
    return (uint32_t)constrain((int)roundf(value), 0, (int)pwmMaxValue(cfg));
}

void resetFlightController(FlightState& flight) {
    flight.iRoll = 0.0f;
    flight.iPitch = 0.0f;
    flight.iYaw = 0.0f;
    flight.loopHz = 0.0f;
    flight.lastControlUs = 0;
}

void updateFlightControl( DroneConfig& cfg,  ImuState& imu, ControlInput& input, SafetyState& safety, MotorState& motors, FlightState& flight, float dt) {
    drainCommands(cfg, imu, input, safety, motors, flight);
    if (!safety.armed && motors.motorTestOverride && (millis() - motors.lastMotorTestMs < MOTOR_TEST_HOLD_MS)) {
        writeMotorsRaw(cfg, motors, motors.value[MOTOR_FL_INDEX], motors.value[MOTOR_FR_INDEX], motors.value[MOTOR_BL_INDEX], motors.value[MOTOR_BR_INDEX]);
        return;
    }
    motors.motorTestOverride = false;

    updateFailsafe(safety, cfg, input);

    if (!safety.armed) {
        flight.iRoll = flight.iPitch = flight.iYaw = 0.0f;
        writeMotors(cfg, motors, false, 0, 0, 0, 0);
        return;
    }

    const float maxPwm = (float)pwmMaxValue(cfg);
    float throttlePctValue = throttlePercent(input);
    throttlePctValue = constrain(throttlePctValue, cfg.minThrottlePct, cfg.maxThrottlePct);
    float throttle = throttlePctValue * maxPwm / 100.0f;
    float idleFloor = cfg.idleThrPct * maxPwm / 100.0f;
    if (idleFloor > throttle) throttle = idleFloor;

    float scale = maxPwm / 255.0f;
    float stickRollMix = input.roll * STICK_ROLL_PWM * scale;
    float stickPitchMix = input.pitch * STICK_PITCH_PWM * scale;

    float rollOut = 0.0f, pitchOut = 0.0f, yawOut = 0.0f;
    if (cfg.pidEnabled) {
        float targetRoll = input.roll * cfg.maxTiltDeg;
        float targetPitch = input.pitch * cfg.maxTiltDeg;
        float targetYawRate = input.yaw * cfg.maxYawRateDps;

        float errRoll = targetRoll - imu.roll;
        float errPitch = targetPitch - imu.pitch;
        float errYaw = targetYawRate - imu.gzRate;

        flight.iRoll = constrain(flight.iRoll + errRoll * dt, -ITERM_LIMIT, ITERM_LIMIT);
        flight.iPitch = constrain(flight.iPitch + errPitch * dt, -ITERM_LIMIT, ITERM_LIMIT);
        flight.iYaw = constrain(flight.iYaw + errYaw * dt, -ITERM_LIMIT, ITERM_LIMIT);

        rollOut = (cfg.kpRoll * errRoll) + (cfg.kiRoll * flight.iRoll) - (cfg.kdRoll * imu.gxRate);
        pitchOut = (cfg.kpPitch * errPitch) + (cfg.kiPitch * flight.iPitch) - (cfg.kdPitch * imu.gyRate);
        yawOut = (cfg.kpYaw * errYaw) + (cfg.kiYaw * flight.iYaw) - (cfg.kdYaw * imu.gzRate);

        rollOut = constrain(rollOut, -MAX_ATTITUDE_PID_PWM, MAX_ATTITUDE_PID_PWM) * scale;
        pitchOut = constrain(pitchOut, -MAX_ATTITUDE_PID_PWM, MAX_ATTITUDE_PID_PWM) * scale;
        yawOut = constrain(yawOut, -MAX_YAW_PID_PWM, MAX_YAW_PID_PWM) * scale;
    } else {
        flight.iRoll = flight.iPitch = flight.iYaw = 0.0f;
    }

    float yawMix = yawOut * cfg.yawMixSign;
    float fl = throttle + stickPitchMix + stickRollMix + pitchOut + rollOut - yawMix;
    float fr = throttle + stickPitchMix - stickRollMix + pitchOut - rollOut + yawMix;
    float bl = throttle - stickPitchMix + stickRollMix - pitchOut + rollOut + yawMix;
    float br = throttle - stickPitchMix - stickRollMix - pitchOut - rollOut - yawMix;

    writeMotors(cfg, motors, true,
        controlToPwm(cfg, fl),
        controlToPwm(cfg, fr),
        controlToPwm(cfg, bl),
        controlToPwm(cfg, br));
}
