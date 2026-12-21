#include "ImuMpu6050.h"
#include <math.h>

constexpr uint8_t MPU_ADD = 0x68;
constexpr float GYRO_SCALE = 1.0f / 65.5f;
constexpr float ACCEL_SCALE = 1.0f  / 4096.0f;



/* ─────────────────────────────────────────────────────────────
   Filter state and coefficients for getImuData()
   All `static` = private to this file, persists across calls
   ───────────────────────────────────────────────────────────── */

static constexpr float B_GYRO  = 0.10f;   // gyro LP coefficient (fusion copy)
static constexpr float B_ACCEL = 0.14f;   // accel LP coefficient (after median)
static constexpr float B_RATE = 0.5f;   // ~50% coefficient → cutoff ~80 Hz at 1 kHz


// IIR low-pass state — previous output of each filter
static float gxLP = 0, gyLP = 0, gzLP = 0;    // gyro fusion LP
static float axLP = 0, ayLP = 0, azLP = 0;    // accel LP (after median)
static float gxRateLP = 0, gyRateLP = 0, gzRateLP = 0;

// Median filter history — last 2 raw samples per accel axis
static float axH0 = 0, axH1 = 0;
static float ayH0 = 0, ayH1 = 0;
static float azH0 = 0, azH1 = 0;

// First-call seed flag (prevents startup ramp)
static bool imuFilterInit = false;

static float axClean = 0.0f;
static float ayClean = 0.0f;
static float azClean = 0.0f;
static float gxClean = 0.0f;
static float gyClean = 0.0f;
static float gzClean = 0.0f;


static float axBias = 0.0f, ayBias = 0.0f, azBias = 0.0f;
static float gxBias = 0.0f, gyBias = 0.0f, gzBias = 0.0f;






// ── Tuning ───────────────────────────────────────────────────
// beta: how much to trust accel vs gyro.
//   0.01 → very smooth, slow drift correction
//   0.04 → good default
//   0.10 → fast correction, noisier output
//   0.30 → aggressive; only for very agile drones

// ── Quaternion state ─────────────────────────────────────────
static float q0 = 1.0f, q1 = 0.0f, q2 = 0.0f, q3 = 0.0f;





static int16_t read_data(){
  const uint8_t high_byte = Wire.read();
  const uint8_t low_byte = Wire.read();
  return (int16_t)((high_byte << 8) | low_byte);
}


static bool readRaw(float& ax, float& ay, float& az, float& gx, float& gy, float& gz) {
    Wire.beginTransmission(MPU_ADD);
    Wire.write(0X3B);
    if(Wire.endTransmission(false) != 0) return false;
    if(Wire.requestFrom(MPU_ADD,(uint8_t)14,true)!= 14 ) return false ;

    ax = read_data()*ACCEL_SCALE;
    ay = read_data()*ACCEL_SCALE;
    az = read_data()*ACCEL_SCALE;
    (void) read_data();
    gx = read_data()*GYRO_SCALE;
    gy = read_data()*GYRO_SCALE;
    gz = read_data()*GYRO_SCALE;

    return true;
}


static void madgwickInit(ImuState& imu) {
    q0 = 1.0f; q1 = 0.0f; q2 = 0.0f; q3 = 0.0f;
    imu.roll = imu.pitch = imu.yaw = 0.0f;
}


static void madgwickUpdate(ImuState& imu, float beta, float dt) {
    const float gx = imu.gx * 0.017453292519943295f;
    const float gy = imu.gy * 0.017453292519943295f;
    const float gz = imu.gz * 0.017453292519943295f;
    float ax = imu.ax, ay = imu.ay, az = imu.az;

    float qDot1 = 0.5f * (-q1 * gx - q2 * gy - q3 * gz);
    float qDot2 = 0.5f * ( q0 * gx + q2 * gz - q3 * gy);
    float qDot3 = 0.5f * ( q0 * gy - q1 * gz + q3 * gx);
    float qDot4 = 0.5f * ( q0 * gz + q1 * gy - q2 * gx);

    if (!(ax == 0.0f && ay == 0.0f && az == 0.0f)) {
        float recipNorm = 1.0f / sqrtf(ax*ax + ay*ay + az*az);
        ax *= recipNorm; ay *= recipNorm; az *= recipNorm;

        const float _2q0 = 2.0f*q0, _2q1 = 2.0f*q1;
        const float _2q2 = 2.0f*q2, _2q3 = 2.0f*q3;
        const float _4q0 = 4.0f*q0, _4q1 = 4.0f*q1, _4q2 = 4.0f*q2;
        const float _8q1 = 8.0f*q1, _8q2 = 8.0f*q2;
        const float q0q0 = q0*q0, q1q1 = q1*q1;
        const float q2q2 = q2*q2, q3q3 = q3*q3;

        float s0 = _4q0*q2q2 + _2q2*ax + _4q0*q1q1 - _2q1*ay;
        float s1 = _4q1*q3q3 - _2q3*ax + 4.0f*q0q0*q1 - _2q0*ay
                 - _4q1 + _8q1*q1q1 + _8q1*q2q2 + _4q1*az;
        float s2 = 4.0f*q0q0*q2 + _2q0*ax + _4q2*q3q3 - _2q3*ay
                 - _4q2 + _8q2*q1q1 + _8q2*q2q2 + _4q2*az;
        float s3 = 4.0f*q1q1*q3 - _2q1*ax + 4.0f*q2q2*q3 - _2q2*ay;

        recipNorm = 1.0f / sqrtf(s0*s0 + s1*s1 + s2*s2 + s3*s3);
        s0 *= recipNorm; s1 *= recipNorm;
        s2 *= recipNorm; s3 *= recipNorm;

        qDot1 -= beta * s0;
        qDot2 -= beta * s1;
        qDot3 -= beta * s2;
        qDot4 -= beta * s3;
    }

    q0 += qDot1 * dt;
    q1 += qDot2 * dt;
    q2 += qDot3 * dt;
    q3 += qDot4 * dt;

    float recipNorm = 1.0f / sqrtf(q0*q0 + q1*q1 + q2*q2 + q3*q3);
    q0 *= recipNorm; q1 *= recipNorm;
    q2 *= recipNorm; q3 *= recipNorm;

    imu.roll  = atan2f(2.0f*(q0*q1 + q2*q3), 1.0f - 2.0f*(q1*q1 + q2*q2)) * 57.29577951308232f;

    float pitchArg = 2.0f * (q0*q2 - q3*q1);
    if (pitchArg >  1.0f) pitchArg =  1.0f;
    if (pitchArg < -1.0f) pitchArg = -1.0f;
    imu.pitch = asinf(pitchArg) * 57.29577951308232f;

    imu.yaw   = atan2f(2.0f*(q0*q3 + q1*q2), 1.0f - 2.0f*(q2*q2 + q3*q3)) * 57.29577951308232f;
}



bool initIMU(const DroneConfig& cfg){
   /*// start i2c bus 
    // set i2c bus speed 
    // identify mpu x
    // write one byte to one register to wake up the chip
    // onchip low pass filter
    // set the MPU6050 to produce a new data sample every 1 ms
    // set gyro data encoding and scale factor
    // set accel data encoding and scale factor*/ 

    Wire.begin( cfg.wireSda, cfg.wireScl);
    Wire.setClock(400000);
    delay(50);

    // wake up chip 
    Wire.beginTransmission(MPU_ADD);
    Wire.write(0x6B);
    Wire.write(0x00);
    Wire.endTransmission(true);
    delay(10);

    // onchip low pass filter

    Wire.beginTransmission(MPU_ADD);
    Wire.write(0x1A);
    Wire.write(0x00);
    Wire.endTransmission(true);


    //sets the MPU6050 to produce a new sample every 1 ms
    Wire.beginTransmission(MPU_ADD);
    Wire.write(0x19);
    Wire.write(0x00);
    Wire.endTransmission(true);


    //gyro encoding 
    Wire.beginTransmission(MPU_ADD);
    Wire.write(0x1B); //gyro_config address
    Wire.write(0X08); // sets ±500 °/s  and scale factor 65.5
    Wire.endTransmission(true);


     //accel encoding 
    Wire.beginTransmission(MPU_ADD);
    Wire.write(0x1C); // accel_config address 
    Wire.write(0x10); // sets ±8 g and scale factor 4096.0
    Wire.endTransmission(true);


    Serial.println("MPU6050 Initialised.......");
    delay(10);
    return true;
}



bool calibrateIMU(ImuState& imu) {

  const int samples      = 500;
  int good_samples = 0;
  float axSum = 0.0f  ,aySum = 0.0f  ,azSum = 0.0f;
  float gxSum = 0.0f  ,gySum = 0.0f  ,gzSum = 0.0f;

  Serial.println("IMU calibrating............");
  delay(500);  //500

  for(int i = 0; i < samples; i++){
    float rax, ray, raz, rgx, rgy, rgz;
    if (readRaw(rax, ray, raz, rgx, rgy, rgz)){
      axSum += rax; aySum += ray;  azSum += raz;
      gxSum += rgx; gySum += rgy;  gzSum += rgz;
      good_samples++;
      
    }

    delay(2);
    if ((i & 0x1F) == 0) yield();

  }

  if(good_samples < samples/2){
    imu.calibrated = false;
    Serial.println("Calibration Failed many errors.........");
    return false;
  }

    axBias = axSum  /good_samples;
    ayBias = aySum / good_samples;
    azBias = (azSum / good_samples) - 1.0f;

    gxBias = gxSum / good_samples;
    gyBias = gySum / good_samples;
    gzBias = gzSum / good_samples;

   
  //sanity check on the obtained values if they are in an expected usable range 

  if(fabs(gxBias)>20.0f || fabs(gyBias)>20.0f || fabs(gzBias)>20.0f ){
    Serial.println("Calibration Failed gyro error over head ........ ");
    return false;
  }

  if(fabs(azBias) > 0.5f){
    Serial.println("Calibration Failed accel z error over head...... ");
    return false;
  }


  madgwickInit(imu);
  imu.calibrated = true;
  imuFilterInit = false;   // re-seed LP filters with the new bias on next readIMU
  Serial.println("IMU calibration done.");
  return true;
}




// 3-sample median — returns the middle value
static inline float median3(float a, float b, float c) {
    return fmaxf(fminf(a, b), fminf(fmaxf(a, b), c));
}


bool readIMU(ImuState& imu, const DroneConfig& cfg, float dt) {
    if (!readRaw(imu.ax, imu.ay, imu.az, imu.gx, imu.gy, imu.gz)) return false;


    axClean = imu.ax;
    ayClean = imu.ay;
    azClean = imu.az;
    gxClean = imu.gx;
    gyClean = imu.gy;
    gzClean = imu.gz;

    // ── 1. Remove calibration bias from raw ───────────────────
    axClean -= axBias;
    ayClean -= ayBias;
    azClean -= azBias;
    gxClean -= gxBias;
    gyClean -= gyBias;
    gzClean -= gzBias;


   
    // ── 2. First-call init: seed filters with current reading ─
    // Prevents startup ramp: without this, filters start from 0
    // and take ~50 samples to catch up → attitude estimate jerks.
    if (!imuFilterInit) {
        gxLP = gxClean;  gyLP = gyClean;  gzLP = gzClean;
        axLP = axClean;  ayLP = ayClean;  azLP = azClean;
        gxRateLP  = gxClean;  gyRateLP  = gyClean; gzRateLP  = gzClean;
        axH0 = axH1 = axClean;
        ayH0 = ayH1 = ayClean;
        azH0 = azH1 = azClean;
        imuFilterInit = true;
    }



    // Second filter — rate path only — higher cutoff, less delay, less noise
    gxRateLP = (1.0f - B_RATE) * gxRateLP + B_RATE * gxClean;
    gyRateLP = (1.0f - B_RATE) * gyRateLP + B_RATE * gyClean;
    gzRateLP = (1.0f - B_RATE) * gzRateLP + B_RATE * gzClean;

    imu.gxRate = gxRateLP;
    imu.gyRate  = gyRateLP;
    imu.gzRate  = gzRateLP;

    // ── 3. Gyro raw copy → rate loop ──────────────────────────
    // // No filter. Needs to be as fresh as possible.
    // imu.gxRate = gxClean;
    // imu.gyRate = gyClean;
    // imu.gzRate = gzClean;

    // ── 4. Gyro LP filtered copy → fusion ─────────────────────
    //   new = (1-B)*old + B*raw
    // B=0.10 → ~16 Hz cutoff at 1 kHz loop rate
    gxLP = (1.0f - B_GYRO) * gxLP + B_GYRO * gxClean;
    gyLP = (1.0f - B_GYRO) * gyLP + B_GYRO * gyClean;
    gzLP = (1.0f - B_GYRO) * gzLP + B_GYRO * gzClean;

    imu.gx = gxLP;
    imu.gy = gyLP;
    imu.gz = gzLP;

    // ── 5. Accel: median3 → then LP → fusion ──────────────────
    // Median uses {current, previous, 2-ago}; kills spikes.
    const float axMed = median3(axClean, axH0, axH1);
    const float ayMed = median3(ayClean, ayH0, ayH1);
    const float azMed = median3(azClean, azH0, azH1);

    // Shift history for next call:
    //   axH1 = 2-ago  becomes  axH1 = 3-ago? No —
    //   old axH0 moves to axH1 (now "2-ago")
    //   current becomes new axH0 ("last sample")
    axH1 = axH0;  axH0 = axClean;
    ayH1 = ayH0;  ayH0 = ayClean;
    azH1 = azH0;  azH0 = azClean;

    // Then LP filter the median output
    axLP = (1.0f - B_ACCEL) * axLP + B_ACCEL * axMed;
    ayLP = (1.0f - B_ACCEL) * ayLP + B_ACCEL * ayMed;
    azLP = (1.0f - B_ACCEL) * azLP + B_ACCEL * azMed;

    imu.ax = axLP;
    imu.ay = ayLP;
    imu.az = azLP;

    madgwickUpdate(imu, cfg.madgwickBeta, dt);
    imu.lastUpdateUs = micros();
    return true;

}


