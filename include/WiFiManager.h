#pragma once

#include "Config.h"

void wifiApply();
void wifiUpdate();
void wifiStatus(JsonObject o);
void wifiScan(JsonObject o);
void wifiSchedule();
uint32_t wifiScanRevision();
