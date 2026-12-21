#ifndef DRONE_WEB_API_H
#define DRONE_WEB_API_H

#include <Arduino.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include "Config.h"
#include "FlightController.h"
#include "HTML.h"
#include "ImuMpu6050.h"
#include "Motors.h"
#include "Safety.h"

void initWebApi(WebServer& server, WebSocketsServer& ws, DroneConfig& cfg);
void sendTelemetry(WebSocketsServer& ws);

#endif
