#pragma once

#include "Config.h"

void relayInit();
void relayBoot();
void relaySet(bool on);
void relayShutdown();
void relayTick();
void relayUpdate();
bool relayPrepareReboot();
void relayStatus(JsonObject o);
void relayConfigChanged(bool oldInch);

bool relayIsOn();
uint32_t relayRevision();
