#include "RelayController.h"

static constexpr uint8_t RELAY_PIN = 3;
static uint32_t revision = 0;

uint32_t relayRevision() { return revision; }

static bool state = false, running = false, dirty = false;
static uint32_t started = 0, active = 0, changed = 0;

static bool inch() {
    return cfg["relay"]["inching"]["enabled"].as<bool>();
}

static void output(bool on) {
    if (state != on) {
        ++revision;
        state = on;
        dirty = true;
        changed = millis();
    }

    digitalWrite(RELAY_PIN, on ? LOW : HIGH);
}

void relayInit() {
    digitalWrite(RELAY_PIN, HIGH);
    pinMode(RELAY_PIN, OUTPUT);
}

bool relayIsOn() {
    return state;
}

void relaySet(bool on) {
    if (!on || safeMode) {
        running = false;
        output(false);
        // An explicit OFF can repair stale RESTORE data even if already OFF.
        if (!safeMode && !inch() && cfg["relay"]["bootMode"] == "RESTORE" &&
            cfg["relay"]["lastState"].as<bool>() && !dirty) {
            dirty = true;
            changed = millis();
        }
        return;
    }

    if (inch()) {
        if (
            running &&
            cfg["relay"]["inching"]["retriggerPolicy"] == "ignore"
        ) {
            return;
        }

        started = millis();
        ++revision;  // Retrigger also resets the browser countdown.
        active = cfg["relay"]["inching"]["durationMs"].as<uint32_t>();
        running = true;
    }

    output(true);
}

void relayBoot() {
    if (!safeMode && !inch()) {
        auto r = cfg["relay"];

        relaySet(
            r["bootMode"] == "ON" ||
            (
                r["bootMode"] == "RESTORE" &&
                r["lastState"].as<bool>()
            )
        );
    }

    dirty = false;
}

void relayTick() {
    if (safeMode && state) relaySet(false);
    if (running && uint32_t(millis() - started) >= active) {
        relaySet(false);
    }
}

void relayUpdate() {
    relayTick();
    if (
        !safeMode && dirty &&
        !running &&
        uint32_t(millis() - changed) >= 2000
    ) {
        dirty = false;

        if (
            !inch() &&
            cfg["relay"]["bootMode"] == "RESTORE" &&
            cfg["relay"]["lastState"].as<bool>() != state
        ) {
            bool old = cfg["relay"]["lastState"];

            cfg["relay"]["lastState"] = state;

            if (!saveConfig(cfg)) {
                cfg["relay"]["lastState"] = old;
                dirty = true;
                changed = millis();
            }
        }
    }
}

void relayConfigChanged(bool oldInch) {
    if (oldInch != inch()) {
        relaySet(false);
    }
}

void relayStatus(JsonObject o) {
    relayTick();

    o["state"] = state;
    o["gpio"] = RELAY_PIN;
    o["level"] = state ? "LOW" : "HIGH";

    auto i = o["inching"].to<JsonObject>();

    i["enabled"] = inch();
    i["durationMs"] = cfg["relay"]["inching"]["durationMs"];
    i["activeDurationMs"] = running ? active : 0;
    i["running"] = running;

    uint32_t elapsed = millis() - started;

    i["remainingMs"] =
        running && elapsed < active ? active - elapsed : 0;
}

void relayShutdown() {
    running = false;
    output(false);
    dirty = false;
}

// Preserve the actual pre-shutdown state for an intentional reboot, even
// within the two-second debounce window. De-energize before flash I/O.
bool relayPrepareReboot() {
    const bool restore = !safeMode && !inch() &&
        cfg["relay"]["bootMode"] == "RESTORE";
    const bool previous = state;
    relayShutdown();
    if (!restore || cfg["relay"]["lastState"].as<bool>() == previous) return true;
    const bool old = cfg["relay"]["lastState"].as<bool>();
    cfg["relay"]["lastState"] = previous;
    if (saveConfig(cfg)) return true;
    cfg["relay"]["lastState"] = old;
    // Reboot was cancelled. The current OFF output is the new desired state.
    dirty = true;
    changed = millis();
    return false;
}
