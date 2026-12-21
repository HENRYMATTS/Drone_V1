#include "Motors.h"


static uint32_t clampPwm(const DroneConfig& cfg, uint32_t v) {
    uint32_t maxPwm = pwmMaxValue(cfg);
    return v > maxPwm ? maxPwm : v;
}

static const uint8_t MOTOR_LEDC_CH[4] = { 2, 3, 4,5 };

void initMotors(const DroneConfig& cfg) {
    const int pins[4] = { cfg.pinMotorFL, cfg.pinMotorFR,
                          cfg.pinMotorBL, cfg.pinMotorBR };
    for (int i = 0; i < 4; i++) {
        if (!ledcAttachChannel((uint8_t)pins[i], cfg.pwmFrequency,cfg.pwmResolutionBits, MOTOR_LEDC_CH[i])) {
            Serial.printf("Motor %d (pin %d): ledcAttachChannel failed\n",i + 1, pins[i]);
        }
    }
}

void writeMotorsRaw(const DroneConfig& cfg, MotorState& motors, uint32_t fl, uint32_t fr, uint32_t bl, uint32_t br) {
    motors.value[MOTOR_FL_INDEX] = clampPwm(cfg, fl);
    motors.value[MOTOR_FR_INDEX] = clampPwm(cfg, fr);
    motors.value[MOTOR_BL_INDEX] = clampPwm(cfg, bl);
    motors.value[MOTOR_BR_INDEX] = clampPwm(cfg, br);

    ledcWrite((uint8_t)cfg.pinMotorFL, motors.value[MOTOR_FL_INDEX]);
    ledcWrite((uint8_t)cfg.pinMotorFR, motors.value[MOTOR_FR_INDEX]);
    ledcWrite((uint8_t)cfg.pinMotorBL, motors.value[MOTOR_BL_INDEX]);
    ledcWrite((uint8_t)cfg.pinMotorBR, motors.value[MOTOR_BR_INDEX]);
}

void writeMotors(const DroneConfig& cfg, MotorState& motors, bool armed, uint32_t fl, uint32_t fr, uint32_t bl, uint32_t br) {
    if (!armed) {
        fl = fr = bl = br = 0;
    }
    writeMotorsRaw(cfg, motors, fl, fr, bl, br);
}

void stopMotors(const DroneConfig& cfg, MotorState& motors) {
    motors.motorTestOverride = false;
    writeMotorsRaw(cfg, motors, 0, 0, 0, 0);
}
