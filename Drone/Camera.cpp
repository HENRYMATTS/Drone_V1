#include "Camera.h"
#include <WiFi.h>


// Stream lives on its own port so it never blocks the control HTTP server (80)
// or the WebSocket server (81).
static const uint16_t STREAM_PORT = 82;

static WiFiServer streamServer(STREAM_PORT);
static const char* BOUNDARY = "esp32camframe";

static TaskHandle_t streamTaskHandle = nullptr;
static volatile bool streamRunning = false;

static framesize_t currentFrameSize = FRAMESIZE_QVGA;   // 320x240
static int         currentQuality   = 18;               // 0=best, 63=worst
static const int   STREAM_FPS       = 12;               // throttle


bool initCamera() {
   
    camera_config_t config;
    memset(&config, 0, sizeof(config));

    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer   = LEDC_TIMER_0;

    config.pin_d0 = Y2_GPIO_NUM;
    config.pin_d1 = Y3_GPIO_NUM;
    config.pin_d2 = Y4_GPIO_NUM;
    config.pin_d3 = Y5_GPIO_NUM;
    config.pin_d4 = Y6_GPIO_NUM;
    config.pin_d5 = Y7_GPIO_NUM;
    config.pin_d6 = Y8_GPIO_NUM;
    config.pin_d7 = Y9_GPIO_NUM;

    config.pin_xclk  = XCLK_GPIO_NUM;
    config.pin_pclk  = PCLK_GPIO_NUM;
    config.pin_vsync = VSYNC_GPIO_NUM;
    config.pin_href  = HREF_GPIO_NUM;

    config.pin_sccb_sda = SIOD_GPIO_NUM;
    config.pin_sccb_scl = SIOC_GPIO_NUM;

    config.pin_pwdn  = PWDN_GPIO_NUM;
    config.pin_reset = RESET_GPIO_NUM;

    config.xclk_freq_hz = 20000000;
    config.pixel_format = PIXFORMAT_JPEG;



    if (psramFound()) {
      config.frame_size   = currentFrameSize;
      config.jpeg_quality = currentQuality;;
      config.fb_count     = 2;
      config.grab_mode    = CAMERA_GRAB_LATEST;
      Serial.println("Camera: PSRAM detected, using 2 framebuffers.");

    } else {
      config.frame_size   = FRAMESIZE_QVGA;
      config.jpeg_quality = 15;
      config.fb_count     = 1;
      config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
      Serial.println("Camera: no PSRAM, falling back to QVGA single-buffer.");

    }

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
      Serial.printf("[CAM] init failed: 0x%04X\n", err);
      return false;
    }

    sensor_t* s = esp_camera_sensor_get();
    if (s) {
      s->set_brightness(s, 0);
      s->set_contrast(s, 0);
      s->set_saturation(s, 0);
    }
    Serial.println("[CAM] ready");
    return true;
  
}


void setCameraFrameSize(framesize_t fs) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) {
        s->set_framesize(s, fs);
        currentFrameSize = fs;
    }
}

void setCameraQuality(int q) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) {
        q = constrain(q, 0, 63);
        s->set_quality(s, q);
        currentQuality = q;
    }
}


void setCameraBrightness(int v) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) s->set_brightness(s, constrain(v, -2, 2));
}
void setCameraContrast(int v) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) s->set_contrast(s, constrain(v, -2, 2));
}
void setCameraSaturation(int v) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) s->set_saturation(s, constrain(v, -2, 2));
}
void setCameraVFlip(bool on) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) s->set_vflip(s, on ? 1 : 0);
}
void setCameraHMirror(bool on) {
    sensor_t* s = esp_camera_sensor_get();
    if (s) s->set_hmirror(s, on ? 1 : 0);
}




// ─── The background stream task ────────────────────────────────────────
// Pinned to Core 0 so it lives alongside the WiFi stack, away from the
// control loop. It blocks on socket I/O — that's fine, it's on its own core.
static void streamTask(void* /*param*/) {

  unsigned long waitStart = millis();
  while (millis() - waitStart < 15000) {
    if (WiFi.status() == WL_CONNECTED || WiFi.getMode() == WIFI_MODE_AP) break;
    vTaskDelay(pdMS_TO_TICKS(200));
  }
  vTaskDelay(pdMS_TO_TICKS(300));   // grace for the tcpip task to settle

  streamServer.begin();
  streamServer.setNoDelay(true);
  Serial.printf("Stream server listening on :%u\n", STREAM_PORT);

  while (streamRunning) {
      
      WiFiClient client = streamServer.available();
      if (!client) {
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }

      Serial.printf("Stream client connected from %s\n",client.remoteIP().toString().c_str());
      client.setNoDelay(true);

      // client.setTimeout(200);
      // String requestLine = client.readStringUntil('\n');
      // requestLine.trim();

      // uint32_t t0 = millis();
      // while (millis() - t0 < 50) {
      //   while (client.available()) client.read();
      // }
      // if (requestLine.length() == 0) {
      //   client.stop();
      //   continue;
      // }

      // String path = "/";
      // if (requestLine.startsWith("GET ")) {
      //   int a = requestLine.indexOf(' ');
      //   int b = requestLine.indexOf(' ', a + 1);
      //   if (a > 0 && b > a) path = requestLine.substring(a + 1, b);
      // }
      // // Serial.printf("[HTTP] %s\n", requestLine.c_str());


      // Drain the HTTP request line + headers quickly (we ignore them)
      unsigned long reqStart = millis();
      while (client.connected() && millis() - reqStart < 500) {
          if (client.available()) {
                String line = client.readStringUntil('\n');
                if (line.length() <= 1) break;   // empty line = end of headers
          } else {
                vTaskDelay(pdMS_TO_TICKS(1));
          }
      }


      client.print("HTTP/1.1 200 OK\r\n");
      client.print("Content-Type: multipart/x-mixed-replace; boundary=");
      client.print(BOUNDARY);
      client.print("\r\n");
      client.print("Cache-Control: no-cache\r\n");
      client.print("Pragma: no-cache\r\n");
      client.print("Connection: close\r\n");
      client.print("\r\n");

      client.print("--");
      client.print(BOUNDARY);
      client.print("\r\n");


      const unsigned long framePeriodMs = 1000 / STREAM_FPS;

      while (client.connected() && streamRunning) {

          unsigned long frameStart = millis();

          camera_fb_t* fb = esp_camera_fb_get();
          if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
          }
          size_t len = fb->len;
          client.print("Content-Type: image/jpeg\r\n");
          client.printf("Content-Length: %u\r\n\r\n", (unsigned)len);
          size_t sent = client.write(fb->buf, len);
          esp_camera_fb_return(fb);
        

          if (sent != len) break;
          client.print("\r\n--");
          client.print(BOUNDARY);
          client.print("\r\n");
          if (!client.connected()) break;


          unsigned long elapsed = millis() - frameStart;
          if (elapsed < framePeriodMs) {
              vTaskDelay(pdMS_TO_TICKS(framePeriodMs - elapsed));
          } else {vTaskDelay(pdMS_TO_TICKS(1));}
          
      }

      client.stop();
      Serial.println("Stream client disconnected.");

    
    
  }

  streamServer.stop();
  streamTaskHandle = nullptr;
  vTaskDelete(nullptr);

   
}




void startStreamServer() {
    if (streamRunning) return;
    streamRunning = true;
    xTaskCreatePinnedToCore(
        streamTask,
        "cam_stream",
        4096,               // stack — MJPEG writing needs a few KB
        nullptr,
        1,                  // low priority, below WiFi stack
        &streamTaskHandle,
        0                   // Core 0
    );
}


void stopCamera() {
    streamRunning = false;
    vTaskDelay(pdMS_TO_TICKS(150));
    esp_camera_deinit();
    Serial.println("Camera stopped.");
}



