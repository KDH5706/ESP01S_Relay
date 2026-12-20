#include "Config.h"
#include "RelayController.h"
#include "WiFiManager.h"
#include "WebServerManager.h"
#include <ESPAsyncWebServer.h>
#include "RequestPolicy.h"
#include "ConfigPolicy.h"
#include "JsonBudget.h"

using Request = AsyncWebServerRequest;
using Handler = void (*)(Request*);
static AsyncWebServer server(80);
static AsyncEventSource events("/api/events");
static bool rebootPending = false, snapshotPending = false;
static uint32_t rebootAt = 0, configRevision = 0;
static constexpr size_t MAX_STREAMS = 2;
static constexpr size_t MAX_BODY = BodyPool::MAX_BODY;
static BodyPool bodies;
static RelayAdmission relayAdmission;

static void sendJson(Request* req, int code, JsonDocument& d) {
    String s;
    if (d.overflowed() || !s.reserve(measureJson(d)) || !serializeJson(d, s)) {
        req->send(503);
        return;
    }
    auto response = req->beginResponse(code, "application/json", s);
    if (!response) { req->send(503); return; }
    response->addHeader("Cache-Control", "no-store");
    if (code == 401) {
        response->addHeader("WWW-Authenticate", "Basic realm=\"ESP01S\"");
    }
    req->send(response);
}

static void result(Request* req, int code, const char* msg) {
    JsonDocument d;
    d["success"] = code < 400;
    d["message"] = msg;
    sendJson(req, code, d);
}

static bool auth(Request* req) {
    const char* password = cfg["adminPassword"].as<const char*>();
    if (password && req->authenticate("admin", password)) return true;
    result(req, 401, "Authentication required");
    return false;
}

static bool guard(Request* req) {
    if (!auth(req)) return false;
    if (rebootPending) {
        result(req, 503, "Restart pending");
        return false;
    }
    const String& origin = req->header("Origin");
    const String& site = req->header("Sec-Fetch-Site");
    if ((origin.length() && origin != String("http://") + req->host()) ||
        site == "cross-site" || site == "same-site") {
        result(req, 403, "Cross-origin request denied");
        return false;
    }
    return true;
}

static bool jsonType(Request* req) {
    String type = req->contentType();
    int sep = type.indexOf(';');
    if (sep >= 0) type.remove(sep);
    type.trim();
    return type.equalsIgnoreCase("application/json");
}

// Reserve bounded payload storage before queue admission. The disconnect
// callback captures a token, so a stale callback cannot free a reused slot.
static bool isRelayWrite(Request* req) {
    return req->method() == HTTP_POST && req->url() == "/api/relay";
}

static void releaseBody(Request* req) {
    if (auto* slot = bodies.find(req)) bodies.release(req, slot->token);
}

static void receiveBody(Request* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (req->method() == HTTP_GET || !total || total > MAX_BODY ||
        total != req->contentLength() || index > total || len > total - index) return;
    auto* slot = bodies.find(req);
    if (!index && !slot && jsonType(req) && !req->hasHeader("Transfer-Encoding") && !rebootPending) {
        const char* password = cfg["adminPassword"].as<const char*>();
        if (!password || !req->authenticate("admin", password)) return;
        slot = bodies.start(req, total, isRelayWrite(req), millis(), relayAdmission.epoch());
        if (slot) {
            const uint32_t token = slot->token;
            req->onDisconnect([req, token]() { bodies.release(req, token); });
        }
    }
    if (slot && !bodies.append(*slot, data, len, index, total)) releaseBody(req);
}

static bool body(Request* req, JsonDocument& d) {
    auto* slot = bodies.find(req);
    if (!slot || !slot->complete()) {
        releaseBody(req);
        result(req, 503, "Body unavailable");
        return false;
    }
    const auto error = deserializeJson(d, slot->data, slot->total,
                                       DeserializationOption::NestingLimit(8));
    releaseBody(req);
    if (error == DeserializationError::NoMemory || d.overflowed()) {
        result(req, 503, "JSON memory unavailable");
        return false;
    }
    if (error || !d.is<JsonObject>()) {
        result(req, 400, "Invalid JSON");
        return false;
    }
    return true;
}

// Three ordinary FIFO jobs plus an independent OFF slot. Relay bodies are
// parsed at admission and discarded immediately. Hardware remains main-loop only.
struct Job {
    AsyncWebServerRequestPtr request;
    Handler run = nullptr;
    bool on = false;
    uint32_t epoch = 0;
};
static constexpr size_t QUEUE_SIZE = 3;
static RequestFifo<Job, QUEUE_SIZE> jobs;
static AsyncWebServerRequestPtr offRequest;

static void relayReply(Request* req) {
    JsonDocument d;
    relayStatus(d.to<JsonObject>());
    d["success"] = true;
    sendJson(req, 200, d);
}

static void route(const char* path, WebRequestMethodComposite method, Handler run) {
    server.on(path, method, [run](Request* req) {
        if (!guard(req)) { releaseBody(req); return; }
        if (req->method() != HTTP_GET) {
            if (!jsonType(req) || !req->contentLength() || req->hasHeader("Transfer-Encoding")) {
                releaseBody(req); return result(req, 400, "JSON with Content-Length required");
            }
            if (req->contentLength() > MAX_BODY) {
                releaseBody(req); return result(req, 413, "Body too large");
            }
            auto* slot = bodies.find(req);
            if (!slot || !slot->complete()) {
                releaseBody(req); return result(req, 503, "Body unavailable");
            }
        }
        const bool relayWrite = isRelayWrite(req);
        uint32_t epoch = relayAdmission.epoch();
        if (relayWrite) {
            epoch = bodies.find(req)->epoch;
            JsonBudget budget;
            JsonDocument p(&budget);
            if (!body(req, p)) return;
            if (p.size() != 1 || !p["state"].is<bool>())
                return result(req, 400, "Boolean state required");
            if (!p["state"].as<bool>()) {
                if (!relayAdmission.acceptOff()) return result(req, 503, "OFF already pending");
                offRequest = req->pause();
                return;
            }
            if (!relayAdmission.allowsOn(epoch))
                return result(req, 409, "ON superseded by OFF");
        }
        if (jobs.full()) {
            releaseBody(req); return result(req, 503, "Queue full");
        }
        Job job;
        job.request = req->pause();
        job.run = run;
        job.on = relayWrite;
        job.epoch = epoch;
        jobs.push(std::move(job));
    }, nullptr, receiveBody);
}

static void processNext() {
    if (relayAdmission.pending()) {
        // Once authenticated and admitted, OFF remains effective even if the
        // browser disconnects. An earlier ON can never execute afterwards.
        relaySet(false);
        auto req = offRequest.lock();
        offRequest = AsyncWebServerRequestPtr{};
        relayAdmission.completeOff();
        if (req && guard(req.get())) relayReply(req.get());
        return;
    }
    Job job;
    if (!jobs.pop(job)) return;
    auto req = job.request.lock();
    if (!req) return; // Disconnect callback releases the body.
    if (!guard(req.get())) { releaseBody(req.get()); return; }
    if (job.on) {
        if (!relayAdmission.allowsOn(job.epoch))
            return result(req.get(), 409, "ON superseded by OFF");
        if (safeMode) return result(req.get(), 503, "Safe mode");
        relaySet(true);
        relayReply(req.get());
    } else {
        job.run(req.get());
        releaseBody(req.get());
    }
}

static void snapshot(JsonDocument& d) {
    relayStatus(d["relay"].to<JsonObject>());
    wifiStatus(d["wifi"].to<JsonObject>());
    d["system"]["uptime"] = millis() / 1000;
    d["configRevision"] = configRevision;
    d["scanRevision"] = wifiScanRevision();
}

static void status(Request* req) {
    JsonDocument d;
    snapshot(d);
    sendJson(req, 200, d);
}

// Publish complete, non-secret status on changes. A periodic snapshot also
// repairs a dropped event without keeping per-client history on the MCU.
static void publishEvents() {
    static uint32_t last = 0, relayRev = 0, configRev = 0, scanRev = 0;
    static uint32_t ip = 0, apIp = 0;
    static int clients = -1;
    if (!events.count() || rebootPending) return;
    const uint32_t now = millis();
    const uint32_t sta = WiFi.status() == WL_CONNECTED ? uint32_t(WiFi.localIP()) : 0;
    const uint32_t ap = uint32_t(WiFi.softAPIP());
    const int count = WiFi.softAPgetStationNum();
    const char* name = snapshotPending ? "snapshot" :
        relayRev != relayRevision() ? "relay" :
        configRev != configRevision ? "configChanged" :
        scanRev != wifiScanRevision() ? "scanComplete" :
        ip != sta || apIp != ap || clients != count ? "wifi" :
        now - last >= 15000 ? "heartbeat" : nullptr;
    if (!name) return;
    JsonDocument d;
    snapshot(d);
    String s;
    if (d.overflowed() || !s.reserve(measureJson(d)) || !serializeJson(d, s)) return;
    snapshotPending = false;
    last = now;
    relayRev = relayRevision();
    configRev = configRevision;
    scanRev = wifiScanRevision();
    ip = sta;
    apIp = ap;
    clients = count;
    events.send(s, name, 0, 5000);
}

static void getConfig(Request* req) {
    JsonDocument d;

    if (!d.set(cfg) || d.overflowed()) return result(req, 503, "JSON memory unavailable");

    d.remove("adminPassword");
    d["wifi"]["sta"].remove("password");
    d["wifi"]["ap"].remove("password");

    sendJson(req, 200, d);
}

static void putConfig(Request* req) {
    JsonBudget budget;
    JsonDocument p(&budget), next;

    if (!body(req, p)) {
        return;
    }

    // Allow older UI clients and backups to omit or send the former AP switch.
    p["wifi"]["ap"].as<JsonObject>().remove("enabled");
    if (!next.set(cfg)) return result(req, 503, "JSON memory unavailable");

    if (
        !mergePatch(
            next.as<JsonObject>(),
            p.as<JsonObjectConst>()
        ) ||
        next.overflowed() ||
        !validate(next.as<JsonObjectConst>())
    ) {
        result(req, 400, "Invalid configuration");
        return;
    }

    p.clear();
    if (next["relay"]["inching"]["enabled"].as<bool>()) {
        next["relay"]["bootMode"] = "OFF";
    }

    const bool net = cfg["wifi"].as<JsonObjectConst>() != next["wifi"].as<JsonObjectConst>() ||
                     cfg["device"]["hostname"] != next["device"]["hostname"];

    const bool oldInch = cfg["relay"]["inching"]["enabled"].as<bool>();
    if (next["relay"]["bootMode"] == "RESTORE") {
        // An inching-mode transition always turns the output OFF.
        const bool newInch = next["relay"]["inching"]["enabled"].as<bool>();
        next["relay"]["lastState"] = restoreStateForConfig(relayIsOn(), oldInch, newInch);
    }
    if (cfg.as<JsonObjectConst>() == next.as<JsonObjectConst>()) {
        result(req, 200, "Unchanged");
        return;
    }

    if (!saveConfig(next)) {
        result(req, 500, "Save failed");
        return;
    }

    swap(cfg, next);
    ++configRevision;

    relayConfigChanged(oldInch);

    result(req, 200, "Saved");

    if (net) {
        wifiSchedule();
    }
}

static void changeAdminPassword(Request* req) {
    JsonBudget budget;
    JsonDocument request(&budget);

    if (!body(req, request)) {
        return;
    }

    const auto current = request["currentPassword"].as<JsonString>();
    const auto replacement = request["newPassword"].as<JsonString>();

    if (request.size() != 2 || !current || !current.size() || !replacement) {
        result(req, 400, "Current and new passwords are required");
        return;
    }

    const auto saved = cfg["adminPassword"].as<JsonString>();

    if (current != saved) {
        result(req, 422, "Current password is incorrect");
        return;
    }

    if (replacement.size() < 4 || replacement.size() > 32) {
        result(req, 400, "New password must be 4 to 32 characters");
        return;
    }

    for (size_t i = 0; i < replacement.size(); ++i) {
        const char c = replacement.c_str()[i];
        if (c < '!' || c > '~') {
            result(req, 400, "New password must use printable ASCII without spaces");
            return;
        }
    }

    if (replacement == saved) {
        result(req, 400, "New password must differ from the current password");
        return;
    }

    JsonDocument next;

    if (!next.set(cfg) || !next["adminPassword"].set(replacement) ||
        next.overflowed()) {
        result(req, 500, "Save failed");
        return;
    }

    request.clear();
    if (!saveConfig(next)) return result(req, 500, "Save failed");
    swap(cfg, next);
    events.close();
    result(req, 200, "Password changed");
}

static void staticFile(Request* req, const char* path, const char* mime) {
    if (!auth(req)) {
        return;
    }

    if (fsOK && LittleFS.exists(path)) {
        req->send(LittleFS, path, mime);
        return;
    }

    if (!strcmp(path, "/index.html")) {
        req->send(
            503,
            "text/html; charset=utf-8",
            "<!doctype html>"
            "<meta charset=utf-8>"
            "<h1>ESP01S recovery</h1>"
            "<p>Web files unavailable. Disconnect load, "
            "back up settings and upload LittleFS via UART.</p>"
            "<p><a href='/api/status'>Status</a></p>"
        );
    } else {
        result(req, 404, "File unavailable");
    }
}

void webInit() {
    Serial.println("HTTP user: admin");
    Serial.println("HTTP/AP passwords are not logged");

    events.addMiddleware([](Request* req, ArMiddlewareNext next) {
        if (!guard(req)) return;
        if (events.count() >= MAX_STREAMS) return result(req, 503, "Stream limit");
        next();
    });
    events.onConnect([](AsyncEventSourceClient* client) {
        if (events.count() > MAX_STREAMS || rebootPending) client->close();
        else snapshotPending = true;
    });
    server.addHandler(&events);

    server.on("/", HTTP_GET, [](Request* req) { staticFile(req, "/index.html", "text/html; charset=utf-8"); });
    server.on("/index.html", HTTP_GET, [](Request* req) { staticFile(req, "/index.html", "text/html; charset=utf-8"); });
    server.on("/style.css", HTTP_GET, [](Request* req) { staticFile(req, "/style.css", "text/css"); });
    server.on("/script.js", HTTP_GET, [](Request* req) { staticFile(req, "/script.js", "application/javascript"); });

    // Status and configuration API
    route("/api/status", HTTP_GET, status);
    route("/api/config", HTTP_GET, getConfig);
    route("/api/config", HTTP_PUT, putConfig);
    route("/api/system/admin-password", HTTP_PUT, changeAdminPassword);

    // Relay API
    route("/api/relay", HTTP_GET, [](Request* req) {
        JsonDocument d;

        relayStatus(d.to<JsonObject>());

        sendJson(req, 200, d);
    });

    // POST is handled by the priority admission/dispatch path.
    route("/api/relay", HTTP_POST, nullptr);

    // Wi-Fi API
    route("/api/wifi/scan", HTTP_GET, [](Request* req) {
        JsonDocument d;

        wifiScan(d.to<JsonObject>());

        sendJson(req, 200, d);
    });

    route("/api/wifi/status", HTTP_GET, [](Request* req) {
        JsonDocument d;

        wifiStatus(d.to<JsonObject>());

        sendJson(req, 200, d);
    });

    // System information API
    route("/api/system/info", HTTP_GET, [](Request* req) {
        JsonDocument d;

        d["firmware"] = "1.2.1-dev";
        d["flashBytes"] = ESP.getFlashChipRealSize();
        d["freeHeap"] = ESP.getFreeHeap();
        d["maxFreeBlock"] = ESP.getMaxFreeBlockSize();
        d["heapFragmentation"] = ESP.getHeapFragmentation();
        d["streams"] = events.count();
        d["bodyBytes"] = bodies.bytes();
        d["queuedRequests"] = jobs.size() + (relayAdmission.pending() ? 1 : 0);
        d["mac"] = WiFi.macAddress();
        d["resetReason"] = ESP.getResetReason();
        d["safeMode"] = safeMode;

        FSInfo i;

        if (fsOK && LittleFS.info(i)) {
            d["fsTotal"] = i.totalBytes;
            d["fsUsed"] = i.usedBytes;
        }

        sendJson(req, 200, d);
    });

    // System reboot API
    route("/api/system/reboot", HTTP_POST, [](Request* req) {
        JsonBudget budget;
        JsonDocument p(&budget);

        if (!body(req, p)) {
            return;
        }

        if (!relayPrepareReboot()) return result(req, 500, "Restore state save failed; relay OFF, reboot cancelled");
        if (relayAdmission.pending()) return result(req, 409, "Reboot cancelled by OFF");

        rebootPending = true;
        result(req, 200, "Restarting");
        events.close();
        rebootAt = millis();
    });

    // Factory reset API
    route("/api/system/reset", HTTP_POST, [](Request* req) {
        JsonBudget budget;
        JsonDocument p(&budget);

        if (!body(req, p)) {
            return;
        }

        relaySet(false);

        if (!resetConfig()) {
            result(req, 500, "Reset failed");
            return;
        }

        rebootPending = true;
        result(req, 200, "Resetting");
        events.close();
        rebootAt = millis();
    });

    server.onNotFound([](Request* req) { result(req, 404, "Not found"); });
    server.begin();
}

void webUpdate() {
    bodies.expire(millis());
    relayTick();
    processNext();
    if (!rebootPending && !relayAdmission.pending()) relayUpdate();
    publishEvents();
    if (rebootPending && millis() - rebootAt >= 750) ESP.restart();
}
