#ifndef DRONE_CAMERA_H
#define DRONE_CAMERA_H

#include <Arduino.h>
#include "esp_camera.h"

// ─── AI Thinker ESP32-CAM fixed pin map (hardware, not changeable) ───
#define PWDN_GPIO_NUM   32
#define RESET_GPIO_NUM  -1
#define XCLK_GPIO_NUM    0
#define SIOD_GPIO_NUM   26
#define SIOC_GPIO_NUM   27
#define Y9_GPIO_NUM     35
#define Y8_GPIO_NUM     34
#define Y7_GPIO_NUM     39
#define Y6_GPIO_NUM     36
#define Y5_GPIO_NUM     21
#define Y4_GPIO_NUM     19
#define Y3_GPIO_NUM     18
#define Y2_GPIO_NUM      5
#define VSYNC_GPIO_NUM  25
#define HREF_GPIO_NUM   23
#define PCLK_GPIO_NUM   22
#define FLASH_LED_PIN    4

// Initialise the OV2640 and allocate frame buffers.
// Returns true on success.
bool initCamera();

// Start the background stream task. Serves MJPEG on TCP port 82.
void startStreamServer();

// Stop the stream task and release the camera.
void stopCamera();

// Runtime tuning — safe to call while streaming.
void setCameraFrameSize(framesize_t fs);
void setCameraQuality(int q);
void setCameraBrightness(int v);   // -2..+2
void setCameraContrast(int v);     // -2..+2
void setCameraSaturation(int v);   // -2..+2
void setCameraVFlip(bool on);
void setCameraHMirror(bool on);

#endif

