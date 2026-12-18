#include "Config.h"
#include "RelayController.h"
#include "WiFiManager.h"
#include "WebServerManager.h"
#include <ESPAsyncWebServer.h>

using Request = AsyncWebServerRequest;
using Handler = void (*)(Request*);
static AsyncWebServer server(80);
static AsyncEventSource events("/api/events");
static bool rebootPending = false, snapshotPending = false;
static uint32_t rebootAt = 0, configRevision = 0;
static constexpr size_t MAX_STREAMS = 2;
static constexpr size_t MAX_BODY = 4096;

static void sendJson(Request* req, int code, JsonDocument& d) {
    String s;
    if (d.overflowed() || !s.reserve(measureJson(d)) || !serializeJson(d, s)) {
        req->send(503);
        return;
    }
    auto response = req->beginResponse(code, "application/json", s);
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

// The request owns _tempObject and frees it even on a partial upload.
static void receiveBody(Request* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!total || total > MAX_BODY || total != req->contentLength() ||
        index > total || len > total - index) return;
    if (!index && !req->_tempObject && jsonType(req)) {
        const char* password = cfg["adminPassword"].as<const char*>();
        if (!password || !req->authenticate("admin", password)) return;
        req->_tempObject = calloc(total + 1, 1);
    }
    if (req->_tempObject) memcpy(static_cast<char*>(req->_tempObject) + index, data, len);
}

static bool body(Request* req, JsonDocument& d) {
    const char* data = static_cast<const char*>(req->_tempObject);
    if (!data || deserializeJson(d, data, req->contentLength(),
                                 DeserializationOption::NestingLimit(8)) ||
        !d.is<JsonObject>()) {
        result(req, 400, "Invalid JSON");
        return false;
    }
    return true;
}

// ESP8266 cooperative callbacks only enqueue work. Keep FIFO order so an
// earlier ON cannot execute after a later OFF. Reserve one slot for relay writes.
struct Job {
    AsyncWebServerRequestPtr request;
    Handler run;
};
static constexpr size_t QUEUE_SIZE = 4;
static Job jobs[QUEUE_SIZE];
static size_t head = 0, queued = 0;

static void route(const char* path, WebRequestMethodComposite method, Handler run) {
    server.on(path, method, [run](Request* req) {
        if (!guard(req)) return;
        if (req->method() != HTTP_GET) {
            if (!jsonType(req) || !req->contentLength() || req->hasHeader("Transfer-Encoding"))
                return result(req, 400, "JSON with Content-Length required");
            if (req->contentLength() > MAX_BODY) return result(req, 413, "Body too large");
            if (!req->_tempObject) return result(req, 503, "Body unavailable");
        }
        const bool relayWrite = req->method() == HTTP_POST && req->url() == "/api/relay";
        if (queued >= QUEUE_SIZE - (relayWrite ? 0 : 1)) return result(req, 503, "Queue full");
        jobs[(head + queued) % QUEUE_SIZE] = {req->pause(), run};
        ++queued;
    }, nullptr, receiveBody);
}

static void processNext() {
    if (!queued) return;
    Job job = std::move(jobs[head]);
    head = (head + 1) % QUEUE_SIZE;
    --queued;
    auto req = job.request.lock();
    // Password or reboot state may have changed while waiting.
    if (req && guard(req.get())) job.run(req.get());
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
    snapshotPending = false;
    JsonDocument d;
    snapshot(d);
    String s;
    if (d.overflowed() || !s.reserve(measureJson(d)) || !serializeJson(d, s)) return;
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

    d.set(cfg);

    d.remove("adminPassword");
    d["wifi"]["sta"].remove("password");
    d["wifi"]["ap"].remove("password");

    sendJson(req, 200, d);
}

static void putConfig(Request* req) {
    JsonDocument p, next;

    if (!body(req, p)) {
        return;
    }

    // Allow older UI clients and backups to omit or send the former AP switch.
    p["wifi"]["ap"].as<JsonObject>().remove("enabled");
    next.set(cfg);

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

    if (next["relay"]["inching"]["enabled"].as<bool>()) {
        next["relay"]["bootMode"] = "OFF";
    }

    const bool net = cfg["wifi"].as<JsonObjectConst>() != next["wifi"].as<JsonObjectConst>() ||
                     cfg["device"]["hostname"] != next["device"]["hostname"];

    if (cfg.as<JsonObjectConst>() == next.as<JsonObjectConst>()) {
        result(req, 200, "Unchanged");
        return;
    }

    bool oldInch = cfg["relay"]["inching"]["enabled"];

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
    JsonDocument request;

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
        next.overflowed() || !saveConfig(next)) {
        result(req, 500, "Save failed");
        return;
    }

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
    Serial.println("HTTP password: " + cfg["adminPassword"].as<String>());
    Serial.println("AP password: " + cfg["wifi"]["ap"]["password"].as<String>());

    events.addMiddleware([](Request* req, ArMiddlewareNext next) {
        if (!guard(req)) return;
        if (events.count() >= MAX_STREAMS) return result(req, 503, "Stream limit");
        next();
    });
    events.onConnect([](AsyncEventSourceClient* client) {
        if (events.count() >= MAX_STREAMS || rebootPending) client->close();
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

    route("/api/relay", HTTP_POST, [](Request* req) {
        JsonDocument p;

        if (!body(req, p)) {
            return;
        }

        if (p.size() != 1 || !p["state"].is<bool>()) {
            result(req, 400, "Boolean state required");
            return;
        }

        if (safeMode && p["state"].as<bool>()) {
            result(req, 503, "Safe mode");
            return;
        }

        relaySet(p["state"].as<bool>());

        JsonDocument d;

        relayStatus(d.to<JsonObject>());

        d["success"] = true;

        sendJson(req, 200, d);
    });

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

        d["firmware"] = "1.2.0-dev";
        d["flashBytes"] = ESP.getFlashChipRealSize();
        d["freeHeap"] = ESP.getFreeHeap();
        d["maxFreeBlock"] = ESP.getMaxFreeBlockSize();
        d["heapFragmentation"] = ESP.getHeapFragmentation();
        d["streams"] = events.count();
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
        JsonDocument p;

        if (!body(req, p)) {
            return;
        }

        relayShutdown();

        result(req, 200, "Restarting");

        rebootPending = true;
        events.close();
        rebootAt = millis();
    });

    // Factory reset API
    route("/api/system/reset", HTTP_POST, [](Request* req) {
        JsonDocument p;

        if (!body(req, p)) {
            return;
        }

        relayShutdown();

        if (!resetConfig()) {
            result(req, 500, "Reset failed");
            return;
        }

        result(req, 200, "Resetting");

        rebootPending = true;
        events.close();
        rebootAt = millis();
    });

    server.onNotFound([](Request* req) { result(req, 404, "Not found"); });
    server.begin();
}

void webUpdate() {
    processNext();
    relayUpdate();
    publishEvents();
    if (rebootPending && millis() - rebootAt >= 750) ESP.restart();
}
