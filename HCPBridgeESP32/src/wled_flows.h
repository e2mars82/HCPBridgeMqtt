#pragma once
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <vector>
#include "flow_values.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include <atomic>
#include <time.h>
#include <esp_sntp.h>
#include "flow_schedule.h"

// All execution and HTTP traffic runs on a low-priority worker, never on Modbus.
class WledFlows {
    class BoundedResponse : public Stream {
    public:
        String data;
        size_t write(uint8_t c) override { return write(&c, 1); }
        size_t write(const uint8_t *buffer, size_t size) override {
            if (data.length() + size > 8192) return 0;
            return data.concat(reinterpret_cast<const char*>(buffer), size) ? size : 0;
        }
        int available() override { return 0; }
        int read() override { return -1; }
        int peek() override { return -1; }
        void flush() override {}
    };
    struct DoorEvent { uint8_t state; uint32_t at; };
    QueueHandle_t doorEvents = nullptr;
    std::atomic<uint32_t> lostDoorEvents{0};
    String lastDoorEvent = "", busMessage = "Busdaten werden geprueft";
    bool busValid = false;
    int busAge = -1;
    struct Job { int id; uint32_t due; String context; uint8_t edge; };
    static constexpr uint32_t traceCapacity = 48;
    // Nonnegative entries identify edges. Negative entries identify trigger blocks.
    int32_t runtimeEvents[traceCapacity]{};
    uint32_t runtimeSequence = 0;
    uint32_t runtimeTraceCount = 0;

    void recordRuntimeEvent(int32_t event) {
        runtimeEvents[runtimeSequence % traceCapacity] = event;
        ++runtimeSequence;
        if (runtimeTraceCount < traceCapacity) ++runtimeTraceCount;
    }

    void addRuntimeTrace(JsonDocument &status) const {
        status["traceSequence"] = runtimeSequence;
        JsonArray trace = status["traceEdges"].to<JsonArray>();
        uint32_t first = runtimeSequence - runtimeTraceCount;
        for (uint32_t i = 0; i < runtimeTraceCount; ++i)
            trace.add(runtimeEvents[(first + i) % traceCapacity]);
    }
    JsonDocument config, variables, winFields, winResult;
    uint32_t winRequestId = 0;
    String winDevice, winResultHost;
    String winRequestState = "idle", winRequestMessage = "Noch keine WLED-Abfrage";
    bool variablesDirty = false, inspectWin = false;
    uint32_t variableFlushAt = 0;
    Preferences store;
    SemaphoreHandle_t mutex = nullptr;
    std::vector<Job> jobs;
    String last = "Bereit", previous;
    bool seen = false, boot = false, manual = false, previousLight = false;
    static constexpr int maxNodes = 32;
    uint32_t timerAt[maxNodes] = {}, pollAt = 0;
    uint32_t clockPollAt = 0;
    struct LogicState { uint8_t received = 0, truth = 0; int8_t output = -1; };
    LogicState logicStates[maxNodes];
    int8_t switchStates[maxNodes];
    int64_t schedulePrevious = 0, scheduleHighWater[maxNodes] = {};
    inline static std::atomic<uint32_t> ntpSyncAt{0};
    String ntpServer, timezone;
    bool clockSetup = true;
    using Snapshot = void (*)(JsonDocument&);
    Snapshot snapshot;
    bool (*auth)(AsyncWebServerRequest*);
    JsonObject node(int id) {
        for (JsonObject n : config["nodes"].as<JsonArray>()) if (n["id"].as<int>() == id) return n;
        return JsonObject();
    }
    JsonObject definition(const String &name) {
        for (JsonObject v : config["variables"].as<JsonArray>()) if (v["name"].as<String>() == name) return v;
        return JsonObject();
    }
    static constexpr size_t maxConfigBytes = 12288;

    bool loadConfig() {
        const size_t size = store.getBytesLength("graph_v2");
        if (size && size <= maxConfigBytes) {
            std::vector<char> data(size);
            if (store.getBytes("graph_v2", data.data(), size) == size &&
                !deserializeJson(config, static_cast<const char*>(data.data()), size)) return true;
        }
        const String legacy = store.getString("config", "");
        return legacy.length() && !deserializeJson(config, legacy);
    }

    void initializeVariables(JsonDocument &previous) {
        variables.to<JsonObject>();
        for (JsonObject v : config["variables"].as<JsonArray>()) {
            String name = v["name"], type = v["type"];
            JsonVariant dest = variables[name].to<JsonVariant>();
            bool persistent = v["persist"] | true;
            if (persistent && previous[name]["type"].as<String>() == type && !previous[name]["value"].isNull()) {
                String text;
                if (previous[name]["value"].is<const char*>()) text = previous[name]["value"].as<String>();
                else serializeJson(previous[name]["value"], text);
                if (FlowValues::convert(text, type, dest)) continue;
            }
            FlowValues::convert(v["initial"].as<String>(), type, dest);
        }
    }
    void variableSnapshot(JsonDocument &out) {
        out.to<JsonObject>();
        for (JsonObject v : config["variables"].as<JsonArray>()) {
            String name = v["name"]; if (!(v["persist"] | true)) continue;
            out[name]["type"] = v["type"]; out[name]["value"] = variables[name];
        }
    }
    void flushVariables() {
        if (!variablesDirty || millis() - variableFlushAt < 5000) return;
        variableFlushAt = millis(); JsonDocument saved; variableSnapshot(saved); String data; serializeJson(saved, data);
        if (store.putString("vars", data) == data.length()) variablesDirty = false;
        else last = "Fehler: Variablenspeicher nicht geschrieben";
    }
    bool assign(const String &name, const String &text, JsonDocument &target) {
        JsonObject v = definition(name);
        if (v.isNull() || !FlowValues::convert(text, v["type"].as<String>(), target[name].to<JsonVariant>())) {
            last = "Fehler: Wert passt nicht zu Variable " + name; return false;
        }
        return true;
    }
    void commitVariables(JsonDocument &updated) {
        bool changed = false;
        for (JsonPair kv : updated.as<JsonObject>()) {
            if (variables[kv.key()] != kv.value()) {
                variables[kv.key()] = kv.value();
                if (definition(kv.key().c_str())["persist"] | true) changed = true;
            }
        }
        variablesDirty = variablesDirty || changed;
    }
    bool outputVariable(const String &name, JsonDocument &ctx) {
        JsonObject v = definition(name);
        if (v.isNull()) { last = "Fehler: Unbekannte Variable " + name; return false; }
        ctx["input"]["name"] = name; ctx["input"]["type"] = v["type"]; ctx["input"]["value"] = variables[name];
        return true;
    }
    JsonVariant lookup(JsonDocument &ctx, String path) {
        JsonVariant value = ctx.as<JsonVariant>();
        if (path.startsWith("vars.")) { value = variables.as<JsonVariant>(); path = path.substring(5); }
        while (path.length()) { int dot = path.indexOf('.'); String part = dot < 0 ? path : path.substring(0, dot); value = value[part]; if (dot < 0) break; path = path.substring(dot + 1); }
        return value;
    }
    static bool wledBlock(const String &type) {
        return type == "read" || type == "winvar" || type == "preset" || type == "http" || type == "write";
    }
    static void migrate(JsonDocument &d) {
        // Old exports and installed configurations keep their original target.
        if (d["devices"].isNull()) {
            JsonArray devices = d["devices"].to<JsonArray>();
            String host = d["host"] | "";
            if (host.length()) { JsonObject device = devices.add<JsonObject>(); device["id"] = "default"; device["name"] = "WLED 1"; device["host"] = host; d["defaultDevice"] = "default"; }
        }
        if (d["time"].isNull()) {
            JsonObject clock = d["time"].to<JsonObject>();
            clock["server"] = "pool.ntp.org"; clock["timezone"] = "CET-1CEST,M3.5.0,M10.5.0/3";
            clock["locationEnabled"] = false; clock["latitude"] = 0.0; clock["longitude"] = 0.0;
        }
    }
    String deviceHost(String id = "") {
        if (!id.length()) id = config["defaultDevice"] | "";
        for (JsonObject device : config["devices"].as<JsonArray>()) if (device["id"].as<String>() == id) return device["host"].as<String>();
        return "";
    }
    void configureClock() {
        if (!clockSetup || !WiFi.isConnected()) return;
        clockSetup = false;
        // SNTP retains server pointers; these members outlive its callbacks.
        sntp_stop();
        ntpServer = config["time"]["server"].as<String>(); timezone = config["time"]["timezone"].as<String>();
        ntpSyncAt.store(0); schedulePrevious = 0;
        sntp_set_time_sync_notification_cb([](struct timeval *value) { ntpSyncAt.store(value->tv_sec); });
        configTzTime(timezone.c_str(), ntpServer.c_str());
    }
    static bool clockValid(time_t now) { return ntpSyncAt.load() > 0 && now >= 1704067200 && int64_t(now) < 4102444800LL; }
    void clockStatus(JsonDocument &d) {
        time_t now = time(nullptr); bool valid = clockValid(now);
        d["clock"]["valid"] = valid; d["clock"]["lastSync"] = ntpSyncAt.load();
        if (!valid) { d["clock"]["message"] = "Warte auf NTP-Zeitsynchronisierung"; return; }
        tm local; localtime_r(&now, &local); char text[48]; strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %Z", &local);
        d["clock"]["local"] = text; d["clock"]["message"] = "NTP-Zeit verfuegbar";
        if (config["time"]["locationEnabled"] == true) {
            for (bool rise : {true, false}) {
                int64_t epoch = FlowSchedule::solarEpoch(local, config["time"]["latitude"], config["time"]["longitude"], rise);
                if (epoch) { time_t target = time_t(epoch); tm event; localtime_r(&target, &event); strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %Z", &event); d["clock"][rise ? "sunrise" : "sunset"] = text; }
                else d["clock"][rise ? "sunrise" : "sunset"] = nullptr;
            }
        }
    }
    void scheduledTriggers(uint32_t uptime, bool active) {
        if (uptime - clockPollAt < 1000) return;
        clockPollAt = uptime; time_t now = time(nullptr);
        if (!active || !clockValid(now)) { schedulePrevious = 0; return; }
        int64_t previous = schedulePrevious; schedulePrevious = now;
        const bool clockAdvanced = FlowSchedule::crossed(previous, now, now);
        tm local{};
        if (!localtime_r(&now, &local)) return;
        const int today = (local.tm_mon + 1) * 100 + local.tm_mday;
        int i = 0;
        for (JsonObject n : config["nodes"].as<JsonArray>()) {
            const int index = i++; if (n["type"] != "trigger") continue;
            String event = n["event"] | ""; bool fire = false;
            bool dateActive = false;
            if (event == "date_range") {
                const int from = FlowSchedule::monthDayKey(n["dateFrom"].as<const char*>());
                const int to = FlowSchedule::monthDayKey(n["dateTo"].as<const char*>());
                const bool inRange = FlowSchedule::inAnnualRange(today, from, to);
                dateActive = inRange;
                const int state = inRange ? 2 : 1;
                fire = scheduleHighWater[index] != state;
                scheduleHighWater[index] = state;
            } else if (!clockAdvanced) {
                continue;
            } else if (event == "ntp_interval") {
                int64_t interval = n["minutes"].as<int>() * 60;
                int64_t target = int64_t(now) / interval * interval;
                fire = FlowSchedule::claim(previous, now, target, target, scheduleHighWater[index]);
            } else if (event == "time" || event == "sunrise" || event == "sunset") {
                for (int delta = -1; delta <= 1 && !fire; ++delta) {
                    tm date; localtime_r(&now, &date); date.tm_mday += delta; date.tm_hour = 12; date.tm_min = date.tm_sec = 0; date.tm_isdst = -1;
                    if (mktime(&date) == time_t(-1)) continue;
                    int64_t key = FlowSchedule::civilDay(date.tm_year + 1900, date.tm_mon + 1, date.tm_mday);
                    int days = n["days"] | 127; if (!(days & (1 << date.tm_wday))) continue;
                    int64_t target = 0;
                    if (event == "time") {
                        String at = n["at"].as<String>(); int hour = at.substring(0, 2).toInt(), minute = at.substring(3, 5).toInt();
                        target = FlowSchedule::dailyEpoch(date, hour, minute);
                        if (!target) continue;
                    } else {
                        target = FlowSchedule::solarEpoch(date, config["time"]["latitude"], config["time"]["longitude"], event == "sunrise");
                        if (!target) continue;
                        target += n["offset"].as<int>() * 60;
                    }
                    fire = FlowSchedule::claim(previous, now, target, key, scheduleHighWater[index]);
                }
            }
            if (fire) {
                JsonDocument ctx;
                ctx["event"] = event;
                ctx["time"]["epoch"] = int64_t(now);
                if (event == "date_range") {
                    ctx["time"]["inRange"] = dateActive;
                    ctx["input"]["type"] = "bool";
                    ctx["input"]["value"] = dateActive;
                }
                fireTrigger(n, ctx, uptime);
                last = "Zeit-Trigger: " + event;
            }
        }
    }
    static bool validComparison(JsonObject test) {
        if (!(test["field"].is<String>() && test["field"].as<String>().length()) ||
            !test["value"].is<String>()) return false;
        const String type = test["kind"] | "";
        const String op = test["op"] | "";
        if (op != "eq" && op != "ne" &&
            !(type == "int" && (op == "lt" || op == "le" || op == "gt" || op == "ge"))) return false;
        if (type != "int" && type != "string" && type != "bool") return false;
        JsonDocument converted;
        return FlowValues::convert(test["value"].as<String>(), type, converted.to<JsonVariant>());
    }
    bool compare(JsonDocument &ctx, JsonObject test) {
        JsonVariant left = lookup(ctx, test["field"].as<String>());
        const String type = test["kind"] | "";
        const String op = test["op"] | "";
        JsonDocument right;
        if (!FlowValues::convert(test["value"].as<String>(), type, right.to<JsonVariant>())) return false;
        if (type == "int" && left.is<int32_t>()) {
            const int32_t a = left.as<int32_t>(), b = right.as<int32_t>();
            if (op == "lt") return a < b;
            if (op == "le") return a <= b;
            if (op == "gt") return a > b;
            if (op == "ge") return a >= b;
            return op == "eq" ? a == b : a != b;
        }
        bool equal;
        if (type == "bool" && left.is<bool>()) equal = left.as<bool>() == right.as<bool>();
        else if (type == "string" && left.is<const char*>()) equal = left.as<String>() == right.as<String>();
        else return false;
        return op == "eq" ? equal : !equal;
    }
    bool readWin(const String &device = "") {
        if (!WiFi.isConnected()) { last = "Fehler: WLAN nicht verbunden"; return false; }
        String host = deviceHost(device); if (!host.length()) { last = "Fehler: WLED-Geraet fehlt"; return false; }
        WiFiClient client; HTTPClient h; h.setConnectTimeout(1500); h.setTimeout(2000);
        if (!h.begin(client, "http://" + host + "/win")) { last = "Fehler: HTTP Start"; return false; }
        int code = h.GET(); BoundedResponse response;
        if (code < 200 || code >= 300) {
            last = "WLED /win: HTTP " + String(code);
            if (code < 0) last += " (" + HTTPClient::errorToString(code) + ")";
            h.end(); return false;
        }
        if (h.getSize() > 8192) { h.end(); last = "WLED /win: Antwort groesser als 8192 Byte"; return false; }
        int received = h.writeToStream(&response);
        if (received < 0) { h.end(); last = "WLED /win: Lesefehler " + String(received) + " (" + HTTPClient::errorToString(received) + ")"; return false; }
        if (!response.data.length()) { h.end(); last = "WLED /win: Leere HTTP-Antwort"; return false; }
        h.end(); JsonDocument parsed; String error;
        if (!FlowValues::parseWin(response.data, parsed, error)) { last = "Fehler: " + error; return false; }
        winFields.set(parsed); last = "WLED " + host + " /win gelesen"; return true;
    }
    bool http(bool write, JsonDocument &body, const String &query = "", const String &device = "") {
        if (!WiFi.isConnected()) { last = "Fehler: WLAN nicht verbunden"; return false; }
        WiFiClient client;
        HTTPClient h;
        h.setConnectTimeout(750); h.setTimeout(750);
        String host = deviceHost(device); if (!host.length()) { last = "Fehler: WLED-Geraet fehlt"; return false; }
        if (!h.begin(client, "http://" + host + (query.length() ? "/win&" + query : String("/json/state")))) { last = "Fehler: HTTP Start"; return false; }
        int code;
        if (write) {
            String payload; serializeJson(body, payload);
            h.addHeader("Content-Type", "application/json"); code = h.POST(payload);
        } else code = h.GET();
        bool ok = code >= 200 && code < 300;
        if (ok && !write && !query.length()) {
            // HTTPClient decodes chunked transfer into a strictly bounded sink.
            BoundedResponse response;
            if (h.getSize() > 8192 || h.writeToStream(&response) < 0) ok = false;
            else ok = !deserializeJson(body, response.data) && body.is<JsonObject>();
            if (!ok) { h.end(); last = "Fehler: WLED-Status ungueltig oder groesser als 8192 Byte"; return false; }
        }
        last = ok ? "WLED OK (HTTP " + String(code) + ")" : "WLED Fehler (HTTP " + String(code) + ")";
        h.end(); return ok;
    }
    void enqueue(int id, const String &ctx, uint32_t due, uint8_t edge) {
        if (jobs.size() >= 16) { last = "Fehler: Ablaufwarteschlange voll"; return; }
        jobs.push_back({id, due, ctx, edge});
    }
    static bool wiredLogic(JsonObject block) {
        return !block["inputs"].isNull() &&
            (block["type"] == "and" || block["type"] == "or" || block["type"] == "not");
    }
    static int logicPin(const String &input) {
        if (input.length() != 6 || !input.startsWith("logic") || input[5] < '1' || input[5] > '8') return -1;
        return input[5] - '1';
    }
    int blockSlot(int id) {
        int slot = 0;
        for (JsonObject item : config["nodes"].as<JsonArray>()) {
            if (item["id"].as<int>() == id) return slot;
            ++slot;
        }
        return -1;
    }
    bool evaluateWiredLogic(JsonObject block, JsonDocument &ctx, uint8_t edgeIndex, bool &result) {
        JsonArray edges = config["edges"].as<JsonArray>();
        const int pin = logicPin(edges[edgeIndex]["input"].as<String>());
        if (pin < 0) return false;
        const int slot = blockSlot(block["id"].as<int>());
        const int count = block["inputs"].as<int>();
        if (slot < 0 || slot >= maxNodes || pin >= count || count < 1 || count > 8) return false;
        const String type = ctx["input"]["type"] | "";
        JsonVariant value = ctx["input"]["value"];
        bool truth;
        if (type == "bool" && value.is<bool>()) truth = value.as<bool>();
        else if (type == "int" && value.is<int32_t>()) truth = value.as<int32_t>() != 0;
        else if (type == "string" && value.is<const char*>()) truth = value.as<String>().length() != 0;
        else return false;

        LogicState &state = logicStates[slot];
        const uint8_t bit = 1U << pin;
        state.received |= bit;
        if (truth) state.truth |= bit;
        else state.truth &= ~bit;
        const unsigned mask = (1U << count) - 1;
        if (state.received != mask) return false;
        result = block["type"] == "or" ? state.truth != 0 : state.truth == mask;
        if (block["type"] == "not" || (block["negate"] | false)) result = !result;
        if (state.output == int(result)) return false;
        state.output = result;
        return true;
    }
    void next(int id, int port, JsonDocument &ctx, uint32_t due) {
        String data; serializeJson(ctx, data);
        if (data.length() > 4096) { last = "Fehler: Statusdaten zu gross"; return; }
        uint8_t edgeIndex = 0;
        for (JsonObject e : config["edges"].as<JsonArray>()) {
            const uint8_t index = edgeIndex++;
            if (e["from"].as<int>() == id && (e["port"] | 0) == port) {
                // Existing event connections still run only when a date range becomes true.
                if (ctx["event"] == "date_range" && ctx["time"]["inRange"] == false &&
                    node(id)["event"] == "date_range" && e["input"] != "select" && logicPin(e["input"].as<String>()) < 0) continue;
                JsonDocument outgoing; outgoing.set(ctx);
                if (e["input"] == "int") {
                    if (ctx["input"]["type"] != "int" || !ctx["input"]["value"].is<int>()) { last = "Fehler: int-Eingang ohne int-Wert"; continue; }
                    outgoing["presetInput"] = ctx["input"]["value"];
                } else outgoing.remove("presetInput");
                String serialized; serializeJson(outgoing, serialized);
                if (serialized.length() <= 4096) enqueue(e["to"], serialized, due, index);
                else last = "Fehler: Statusdaten zu gross";
            }
        }
    }
    void fireTrigger(JsonObject node, JsonDocument &context, uint32_t now) {
        const int id = node["id"].as<int>();
        recordRuntimeEvent(-id);
        next(id, 0, context, now);
    }
    void trigger(const String &event) {
        for (JsonObject n : config["nodes"].as<JsonArray>()) {
            if (n["type"] == "trigger" && n["event"].as<String>() == event) {
                JsonDocument ctx; ctx["event"] = event;
                fireTrigger(n, ctx, millis());
            }
        }
    }
    void tick() {
        configureClock();
        flushVariables();
        if (inspectWin) {
            inspectWin = false;
            bool ok = readWin(winDevice);
            winRequestState = ok ? "done" : "error"; winRequestMessage = last;
            if (ok) winResult.set(winFields); else winResult.clear();
            return;
        }
        uint32_t now = millis();
        bool active = (config["enabled"] | false) && WiFi.isConnected();
        scheduledTriggers(now, active);
        DoorEvent event;
        while (doorEvents && xQueueReceive(doorEvents, &event, 0) == pdTRUE) {
            if (!active || now - event.at > 10000) continue;
            static const char *names[] = {"open", "opening", "closed", "closing", "open h", "opening v", "venting", "opening h", "stopped"};
            if (event.state < sizeof(names) / sizeof(names[0])) { lastDoorEvent = names[event.state]; trigger(lastDoorEvent); trigger("change"); }
        }
        if (now - pollAt >= 250) {
            pollAt = now; JsonDocument state; snapshot(state);
            busValid = state["valid"] | false; busAge = state["busResponseAge"] | -1;
            busMessage = busValid ? "Bus aktiv" : (busAge < 0 ? "Kein Buspaket seit Start: Board, RS485-Pins und Busanmeldung pruefen" : "Busdaten veraltet: keine zuverlaessige Torerkennung");
            if (active && busValid) {
                bool light = state["light"] | false;
                if (seen && light != previousLight) trigger(light ? "light_on" : "light_off");
                previousLight = light; seen = true;
            } else seen = false;
        }
        if (!active) return;
        if (!boot) { boot = true; trigger("boot"); }
        if (manual) { manual = false; trigger("manual"); }
        int i = 0;
        for (JsonObject n : config["nodes"].as<JsonArray>()) {
            if (n["type"] == "trigger" && n["event"] == "timer") {
                uint32_t interval = n["ms"] | 10000;
                if (now - timerAt[i] >= interval) {
                    timerAt[i] = now; JsonDocument ctx; ctx["event"] = "timer"; fireTrigger(n, ctx, now);
                }
            }
            ++i;
        }
        // One job per tick, with bounded fan-out and acyclic graphs.
        for (size_t j = 0; j < jobs.size(); ++j) {
            if (int32_t(now - jobs[j].due) < 0) continue;
            Job job = jobs[j]; jobs.erase(jobs.begin() + j);
            recordRuntimeEvent(job.edge);
            JsonObject n = node(job.id); if (n.isNull()) return;
            JsonDocument ctx; deserializeJson(ctx, job.context);
            String type = n["type"].as<String>(); int port = 0;
            if (type == "bridge") { JsonDocument s; snapshot(s); ctx["bridge"] = s.as<JsonVariant>(); }
            else if (type == "read") { JsonDocument s; if (!http(false, s, "", n["device"] | "")) return; ctx["wled"] = s.as<JsonVariant>(); ctx["wledDevice"] = n["device"] | ""; }
            else if (type == "setvar") {
                String value = n["value"].as<String>();
                if (n["from"] == "field") {
                    JsonVariant current = lookup(ctx, n["field"].as<String>());
                    if (current.isNull()) { last = "Fehler: Statusfeld fuer Variable fehlt"; return; }
                    value = ""; if (current.is<const char*>()) value = current.as<String>(); else serializeJson(current, value);
                }
                JsonDocument updated; if (!assign(n["variable"].as<String>(), value, updated)) return;
                commitVariables(updated); if (!outputVariable(n["variable"].as<String>(), ctx)) return;
            } else if (type == "getvar") {
                if (!outputVariable(n["variable"].as<String>(), ctx)) return;
            } else if (type == "winvar") {
                if (!readWin(n["device"] | "")) return;
                JsonDocument updated;
                for (JsonObject m : n["mappings"].as<JsonArray>()) {
                    String field = m["field"]; int index = m["index"] | 0;
                    JsonArray entries = winFields[field].as<JsonArray>();
                    if (entries.isNull() || index >= int(entries.size())) { last = "Fehler: /win Feld fehlt: " + field + "[" + String(index) + "]"; return; }
                    if (!assign(m["variable"].as<String>(), entries[index].as<String>(), updated)) return;
                }
                commitVariables(updated);
                if (!outputVariable(n["variable"].as<String>(), ctx)) return;
            } else if (type == "http" || type == "preset") {
                JsonDocument unused;
                int preset = n["preset"] | 0;
                if (type == "preset" && n["source"] == "input") {
                    if (!ctx["presetInput"].is<int>()) { last = "Fehler: Preset benoetigt den verbundenen int-Eingang"; return; }
                    preset = ctx["presetInput"];
                }
                if (type == "preset" && (preset < 1 || preset > 250)) { last = "Fehler: Preset ausserhalb 1 bis 250"; return; }
                String query = type == "preset" ? "PL=" + String(preset) : n["query"].as<String>();
                if (!http(false, unused, query, n["device"] | "")) return;
            } else if (type == "write") {
                JsonDocument payload;
                if (deserializeJson(payload, n["body"].as<String>())) { last = "Fehler: JSON"; return; }
                if (!http(true, payload, "", n["device"] | "")) return;
            } else if (type == "switch") {
                const int slot = blockSlot(job.id);
                if (slot < 0 || slot >= maxNodes) return;
                JsonArray edges = config["edges"].as<JsonArray>();
                if (edges[job.edge]["input"] == "select") {
                    if (ctx["input"]["type"] == "bool" && ctx["input"]["value"].is<bool>())
                        switchStates[slot] = ctx["input"]["value"].as<bool>();
                    else last = "Weiche erwartet einen booleschen Steuerwert";
                    return;
                }
                if (switchStates[slot] < 0) {
                    last = "Weiche wartet auf Steuerwert";
                    return;
                }
                port = switchStates[slot] ? 0 : 1;
            } else if (type == "and" || type == "or" || type == "if" || type == "not") {
                bool result;
                if (wiredLogic(n)) {
                    if (!evaluateWiredLogic(n, ctx, job.edge, result)) return;
                } else {
                    const bool all = type != "or";
                    result = all;
                    for (JsonObject test : n["tests"].as<JsonArray>()) {
                        const bool matched = compare(ctx, test);
                        if (matched != all) { result = matched; break; }
                    }
                    if (n["negate"] | false) result = !result;
                }
                ctx["input"]["type"] = "bool";
                ctx["input"]["value"] = result;
                ctx["input"].remove("name");
                if (type == "if") port = result ? 0 : 1;
            } else if (type == "condition") {
                JsonVariant value = lookup(ctx, n["field"].as<String>());
                String actual; if (value.is<const char*>()) actual = value.as<String>(); else serializeJson(value, actual);
                String op = n["op"].as<String>(), expected = n["value"].as<String>();
                bool result = false;
                if (!value.isNull()) {
                    if (op == "eq") result = actual == expected;
                    else if (op == "ne") result = actual != expected;
                    else if (value.is<float>() || value.is<int>()) result = op == "gt" ? value.as<float>() > expected.toFloat() : value.as<float>() < expected.toFloat();
                }
                port = result ? 0 : 1;
            }
            next(job.id, port, ctx, millis() + (type == "delay" ? n["ms"].as<uint32_t>() : 0)); return;
        }
    }
public:
    void addOverviewTime(JsonDocument &status) const {
        const time_t now = time(nullptr);
        tm local{};
        if (!clockValid(now) || !localtime_r(&now, &local)) return;

        char dateTime[20];
        if (strftime(dateTime, sizeof(dateTime), "%Y-%m-%dT%H:%M:%S", &local)) {
            status["localDateTime"] = dateTime;
        }
    }

    void captureDoorState(uint8_t state) {
        if (!doorEvents) return;
        DoorEvent event{state, millis()};
        if (xQueueSend(doorEvents, &event, 0) != pdTRUE) ++lostDoorEvents;
    }
    static String validate(JsonDocument &d) {
        migrate(d);
        IPAddress ip;
        if (!d["enabled"].is<bool>() || !d["nodes"].is<JsonArray>() || !d["edges"].is<JsonArray>()) return "Ungueltiges Format";
        if (!d["devices"].is<JsonArray>() || d["devices"].size() > 8) return "Maximal 8 WLED-Geraete";
        auto hasDevice = [&](const String &id) { for (JsonObject device : d["devices"].as<JsonArray>()) if (device["id"].as<String>() == id) return true; return false; };
        for (JsonObject device : d["devices"].as<JsonArray>()) {
            String id = device["id"] | "", name = device["name"] | "", host = device["host"] | "";
            if (!FlowValues::identifier(id) || !name.length() || name.length() > 64) return "WLED: ID oder Name ungueltig";
            if (!ip.fromString(host) || ip[0] == 0 || ip[0] == 127 || ip[0] >= 224 || ip[3] == 255) return "WLED: IPv4-Adresse erforderlich";
            int copies = 0; for (JsonObject other : d["devices"].as<JsonArray>()) if (other["id"] == device["id"]) ++copies;
            if (copies != 1) return "WLED: doppelte Geraete-ID";
        }
        String defaultDevice = d["defaultDevice"] | "";
        if (d["devices"].size() && !hasDevice(defaultDevice)) return "WLED: Standardgeraet auswaehlen";
        // Keep the old field as an export compatibility alias, never a second target.
        d["host"] = "";
        for (JsonObject device : d["devices"].as<JsonArray>()) if (device["id"].as<String>() == defaultDevice) d["host"] = device["host"];
        JsonObject clock = d["time"].as<JsonObject>();
        String server = clock["server"] | "", tz = clock["timezone"] | "";
        if (server.length() < 1 || server.length() > 253) return "NTP-Server fehlt oder ist zu lang";
        for (size_t c = 0; c < server.length(); ++c) if (!isalnum((unsigned char)server[c]) && server[c] != '.' && server[c] != '-') return "Ungueltiger NTP-Server";
        if (tz != "CET-1CEST,M3.5.0,M10.5.0/3" && tz != "UTC0" && tz != "GMT0BST,M3.5.0/1,M10.5.0" && tz != "EST5EDT,M3.2.0,M11.1.0" && tz != "PST8PDT,M3.2.0,M11.1.0" && tz != "AEST-10AEDT,M10.1.0,M4.1.0/3") return "Ungueltige Zeitzone";
        if (!clock["locationEnabled"].is<bool>() || !clock["latitude"].is<double>() || !clock["longitude"].is<double>() || !std::isfinite(clock["latitude"].as<double>()) || !std::isfinite(clock["longitude"].as<double>()) || std::abs(clock["latitude"].as<double>()) > 90 || std::abs(clock["longitude"].as<double>()) > 180) return "Ungueltiger Standort";
        if (!d["variables"].isNull() && !d["variables"].is<JsonArray>()) return "Ungueltige Variablenliste";
        JsonArray vs = d["variables"].as<JsonArray>();
        if (vs.size() > 24) return "Maximal 24 Variablen";
        for (JsonObject v : vs) {
            String name = v["name"] | "", type = v["type"] | "";
            if (!FlowValues::identifier(name) || (type != "string" && type != "int" && type != "bool") || !v["initial"].is<String>() || (!v["persist"].isNull() && !v["persist"].is<bool>())) return "Ungueltige Variablendefinition";
            int copies = 0; for (JsonObject other : vs) if (other["name"].as<String>() == name) ++copies;
            if (copies != 1) return "Doppelter Variablenname";
            JsonDocument converted; if (!FlowValues::convert(v["initial"].as<String>(), type, converted.to<JsonVariant>())) return "Ungueltiger Variablen-Anfangswert";
        }
        auto findVar = [&](const String &name) -> JsonObject { for (JsonObject v : vs) if (v["name"].as<String>() == name) return v; return JsonObject(); };
        JsonArray ns = d["nodes"], es = d["edges"];
        if (ns.size() > maxNodes || es.size() > 48) return "Maximal 32 Bloecke und 48 Verbindungen";
        int ids[maxNodes], degree[maxNodes] = {}; int count = 0;
        for (JsonObject n : ns) {
            if (!n["id"].is<int>() || n["id"].as<int>() < 1) return "Ungueltige Block-ID";
            if (!n["x"].is<float>() || !n["y"].is<float>() || n["x"].as<float>() < 0 || n["x"].as<float>() > 2200 || n["y"].as<float>() < 0 || n["y"].as<float>() > 1500) return "Ungueltige Blockposition";
            int id = n["id"]; for (int k = 0; k < count; ++k) if (ids[k] == id) return "Doppelte Block-ID";
            ids[count++] = id;
            String t = n["type"] | "";
            if (wledBlock(t)) {
                if (!n["device"].isNull() && !n["device"].is<String>()) return "WLED: ungueltige Geraete-ID";
                String target = n["device"] | "";
                if (!hasDevice(target.length() ? target : defaultDevice)) return "Block verweist auf unbekanntes WLED-Geraet";
            }
            if (t != "trigger" && t != "bridge" && t != "read" && t != "condition" && t != "and" && t != "or" && t != "if" && t != "not" && t != "switch" && t != "delay" && t != "preset" && t != "write" && t != "http" && t != "getvar" && t != "setvar" && t != "winvar") return "Unbekannter Block";
            if (t == "trigger") {
                String e = n["event"] | "";
                if (e != "date_range" && e != "time" && e != "ntp_interval" && e != "sunrise" && e != "sunset" && e != "light_on" && e != "light_off" && e != "manual" && e != "boot" && e != "timer" && e != "change" && e != "open" && e != "closed" && e != "opening" && e != "closing" && e != "opening v" && e != "opening h" && e != "open h" && e != "venting" && e != "stopped") return "Unbekannter Trigger";
                if (e == "date_range") {
                    const int from = FlowSchedule::monthDayKey(n["dateFrom"].as<const char*>());
                    const int to = FlowSchedule::monthDayKey(n["dateTo"].as<const char*>());
                    if (!from || !to) return "Ungueltiger NTP-Datumsbereich";
                }
                if (e == "time") {
                    String at = n["at"] | "";
                    if (at.length() != 5 || at[2] != ':' || !isdigit(at[0]) || !isdigit(at[1]) || !isdigit(at[3]) || !isdigit(at[4]) || at.substring(0, 2).toInt() > 23 || at.substring(3).toInt() > 59) return "Uhrzeit muss HH:MM sein";
                }
                if ((e == "time" || e == "sunrise" || e == "sunset") && (!n["days"].isNull() && (!n["days"].is<int>() || n["days"].as<int>() < 1 || n["days"].as<int>() > 127))) return "Mindestens einen Wochentag auswaehlen";
                if (e == "ntp_interval" && (!n["minutes"].is<int>() || n["minutes"].as<int>() < 1 || n["minutes"].as<int>() > 1440)) return "NTP-Intervall: 1 bis 1440 Minuten";
                if (e == "sunrise" || e == "sunset") {
                    if (clock["locationEnabled"] != true) return "Fuer Sonnen-Trigger zuerst den Standort aktivieren";
                    if (!n["offset"].is<int>() || n["offset"].as<int>() < -720 || n["offset"].as<int>() > 720) return "Sonnen-Versatz: -720 bis 720 Minuten";
                }
            }
            if (t == "delay" || (t == "trigger" && n["event"] == "timer")) {
                if (!n["ms"].is<unsigned long>() || n["ms"].as<unsigned long>() > 3600000 || n["ms"].as<unsigned long>() < (t == "delay" ? 0UL : 1000UL)) return "Ungueltige Zeit (Timer ab 1000 ms, maximal 3600000 ms)";
            }
            if (t == "preset") {
                if (!n["source"].isNull() && n["source"] != "literal" && n["source"] != "input") return "Ungueltige Presetquelle";
                if (n["source"] != "input" && (!n["preset"].is<int>() || n["preset"].as<int>() < 1 || n["preset"].as<int>() > 250)) return "Preset muss 1 bis 250 sein";
                if (n["source"] == "input") { int inputs = 0; for (JsonObject e : es) if (e["to"] == n["id"] && e["input"] == "int") ++inputs; if (!inputs) return "Preset: int-Eingang verbinden"; }
            }
            if (t == "getvar" || t == "setvar" || t == "winvar") {
                JsonObject v = findVar(n["variable"].as<String>());
                if (v.isNull()) return "Block verweist auf unbekannte Variable";
                if (t == "setvar") {
                    if (n["from"] != "literal" && n["from"] != "field") return "Ungueltige Variablenquelle";
                    if (n["from"] == "field" && (!n["field"].is<String>() || !n["field"].as<String>().length())) return "Statusfeld fehlt";
                    if (n["from"] == "literal") { JsonDocument converted; if (!n["value"].is<String>() || !FlowValues::convert(n["value"].as<String>(), v["type"].as<String>(), converted.to<JsonVariant>())) return "Wert passt nicht zum Variablentyp"; }
                }
                if (t == "winvar") {
                    if (!n["mappings"].is<JsonArray>() || !n["mappings"].size() || n["mappings"].size() > 24) return "WLED-Zuordnungen fehlen (maximal 24)";
                    bool outputMapped = false;
                    for (JsonObject m : n["mappings"].as<JsonArray>()) {
                        String field = m["field"] | "";
                        if (!field.length() || field.length() > 96 || !m["index"].is<int>() || m["index"].as<int>() < 0 || m["index"].as<int>() > 127 || findVar(m["variable"].as<String>()).isNull()) return "Ungueltige WLED-Zuordnung";
                        if (m["variable"].as<String>() == n["variable"].as<String>()) outputMapped = true;
                        int copies = 0; for (JsonObject other : n["mappings"].as<JsonArray>()) if (other["variable"] == m["variable"]) ++copies;
                        if (copies > 1) return "WLED-Zielvariable doppelt zugeordnet";
                    }
                    if (!outputMapped) return "WLED-Ausgangsvariable muss zugeordnet sein";
                }
            }
            if (t == "http") {
                String q = n["query"] | "";
                if (!q.length() || q.length() > 512) return "HTTP-Parameter fehlen oder sind zu lang";
                for (size_t c = 0; c < q.length(); ++c) if (!isalnum((unsigned char)q[c]) && String("&=~,-._%").indexOf(q[c]) < 0) return "Ungueltige HTTP-Parameter";
            }
            if (t == "write") { JsonDocument p; String s = n["body"] | ""; if (s.length() > 1024 || deserializeJson(p, s) || !p.is<JsonObject>()) return "API-Text muss ein JSON-Objekt sein (max. 1024 Zeichen)"; }
            if (!n["negate"].isNull() && !n["negate"].is<bool>()) return "Ungueltige Negation";
            if (wiredLogic(n)) {
                const int inputs = n["inputs"] | 0;
                if (!n["inputs"].is<int>() || (t == "not" ? inputs != 1 : inputs < 2 || inputs > 8))
                    return "Ungueltige Anzahl an Logikeingaengen";
            } else if (t == "not") {
                return "NICHT benoetigt einen Eingang";
            } else if (t == "and" || t == "or" || t == "if") {
                JsonArray tests = n["tests"].as<JsonArray>();
                if (tests.size() < (t == "if" ? 1 : 2) || tests.size() > (t == "if" ? 1 : 8))
                    return "Ungueltige Anzahl an Vergleichen";
                for (JsonObject test : tests) if (!validComparison(test)) return "Ungueltiger typisierter Vergleich";
            }
            if (t == "condition") { String op = n["op"] | ""; if (!n["field"].is<String>() || !n["value"].is<String>() || (op != "eq" && op != "ne" && op != "gt" && op != "lt")) return "Ungueltige Bedingung"; }
        }
        uint8_t wiredPins[maxNodes]{};
        String pinTypes[maxNodes];
        for (JsonObject e : es) {
            if (!e["from"].is<int>() || !e["to"].is<int>() || !e["port"].is<int>()) return "Ungueltige Verbindung";
            int a = -1, b = -1;
            for (int k = 0; k < count; ++k) { if (ids[k] == e["from"].as<int>()) a = k; if (ids[k] == e["to"].as<int>()) b = k; }
            if (a < 0 || b < 0 || a == b) return "Ungueltige Verbindung";
            String at = ns[a]["type"] | "", bt = ns[b]["type"] | ""; int port = e["port"];
            if (bt == "trigger" || port < 0 || port > (at == "condition" || at == "if" || at == "switch" ? 1 : 0)) return "Ungueltiger Anschluss";
            String input = e["input"] | "flow";
            const int pin = logicPin(input);
            JsonObject destination = ns[b].as<JsonObject>();
            if (bt == "switch") {
                if (input != "flow" && input != "select") return "Ungueltiger Weicheneingang";
                if (input == "select") {
                    if (wiredPins[b]) return "Weichensteuerung bereits belegt";
                    wiredPins[b] = 1;
                    bool booleanOutput = at == "and" || at == "or" || at == "if" || at == "not" ||
                        (at == "trigger" && ns[a]["event"] == "date_range");
                    if (at == "getvar" || at == "setvar" || at == "winvar")
                        booleanOutput = findVar(ns[a]["variable"].as<String>())["type"] == "bool";
                    if (!booleanOutput) return "Weichensteuerung benoetigt einen booleschen Ausgang";
                }
            } else if (wiredLogic(destination)) {
                if (pin < 0 || pin >= destination["inputs"].as<int>()) return "Ungueltiger Logikeingang";
                if (wiredPins[b] & (1U << pin)) return "Logikeingang bereits belegt";
                wiredPins[b] |= 1U << pin;
                String signal;
                if (at == "and" || at == "or" || at == "if" || at == "not" ||
                    (at == "trigger" && ns[a]["event"] == "date_range")) signal = "bool";
                else if (at == "getvar" || at == "setvar" || at == "winvar")
                    signal = findVar(ns[a]["variable"].as<String>())["type"].as<String>();
                if (!signal.length()) return "Logikeingang benoetigt einen typisierten Ausgang";
                if (pinTypes[b].length() && pinTypes[b] != signal) return "Logikeingaenge muessen denselben Datentyp haben";
                pinTypes[b] = signal;
            } else if (input != "flow" && input != "int") return "Unbekannter Eingang";
            if (input == "int") {
                JsonObject variable = findVar(ns[a]["variable"].as<String>());
                if (bt != "preset" || ns[b]["source"] != "input" || (at != "getvar" && at != "setvar" && at != "winvar") || variable.isNull() || variable["type"] != "int") return "int-Eingang erfordert einen int-Variablenausgang";
            }
            int copies = 0;
            for (JsonObject other : es)
                if (other["from"] == e["from"] && other["to"] == e["to"] && other["port"] == e["port"] && String(other["input"] | "flow") == input) ++copies;
            if (copies > 1) return "Doppelte Verbindung";
            ++degree[b];
        }
        for (int step = 0; step < count; ++step) {
            int a = -1; for (int k = 0; k < count; ++k) if (degree[k] == 0) { a = k; break; }
            if (a < 0) return "Kreise sind nicht erlaubt; Timer-Trigger verwenden";
            degree[a] = -1;
            for (JsonObject e : es) if (e["from"].as<int>() == ids[a]) for (int k = 0; k < count; ++k) if (ids[k] == e["to"].as<int>()) --degree[k];
        }
        return "";
    }
    void begin(AsyncWebServer &server, bool (*authenticate)(AsyncWebServerRequest*), Snapshot getSnapshot) {
        auth = authenticate; snapshot = getSnapshot; mutex = xSemaphoreCreateMutex(); doorEvents = xQueueCreate(32, sizeof(DoorEvent));
        for (auto &state : switchStates) state = -1;
        store.begin("wledflows", false);
        if (!loadConfig() || validate(config).length()) deserializeJson(config, "{\"enabled\":false,\"host\":\"\",\"nodes\":[],\"edges\":[]}");
        migrate(config);
        JsonDocument savedVariables; deserializeJson(savedVariables, store.getString("vars", "{}")); initializeVariables(savedVariables);
        server.on(AsyncURIMatcher::exact("/api/flows/win"), HTTP_POST, [this](AsyncWebServerRequest *r) {
            if (!auth(r)) return;
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "Bridge beschaeftigt, erneut versuchen"); return; }
            String requested = r->hasParam("device") ? r->getParam("device")->value() : String("");
            String host = deviceHost(requested);
            if (!host.length()) { xSemaphoreGive(mutex); r->send(409, "text/plain", "WLED-Geraet zuerst speichern"); return; }
            if (winRequestState == "pending") { xSemaphoreGive(mutex); r->send(409, "text/plain", "WLED-Abfrage laeuft bereits"); return; }
            ++winRequestId; inspectWin = true; winResult.clear();
            winDevice = requested.length() ? requested : config["defaultDevice"].as<String>(); winResultHost = host;
            winRequestState = "pending"; winRequestMessage = "WLED /win wird gelesen";
            JsonDocument d; d["id"] = winRequestId; d["state"] = winRequestState; String payload; serializeJson(d, payload);
            xSemaphoreGive(mutex);
            auto response = r->beginResponse(202, "application/json", payload); response->addHeader("Cache-Control", "no-store"); r->send(response);
        });
        server.on(AsyncURIMatcher::exact("/api/flows/win"), HTTP_GET, [this](AsyncWebServerRequest *r) {
            if (!auth(r)) return;
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "WLED-Abfrage laeuft, bitte warten"); return; }
            JsonDocument d; d["id"] = winRequestId; d["state"] = winRequestState;
            d["message"] = winRequestMessage; d["host"] = winResultHost; d["device"] = winDevice;
            if (winRequestState == "done") d["fields"] = winResult.as<JsonVariant>();
            String payload; serializeJson(d, payload); xSemaphoreGive(mutex);
            auto response = r->beginResponse(200, "application/json", payload); response->addHeader("Cache-Control", "no-store"); r->send(response);
        });
        server.on(AsyncURIMatcher::exact("/api/flows"), HTTP_GET, [this](AsyncWebServerRequest *r) {
            if (!auth(r)) return;
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "Beschaeftigt, erneut versuchen"); return; }
            String s; serializeJson(config, s); xSemaphoreGive(mutex); r->send(200, "application/json", s);
        });
        auto handler = new AsyncCallbackJsonWebHandler(AsyncURIMatcher::exact("/api/flows"), [this](AsyncWebServerRequest *r, JsonVariant &json) {
            if (!auth(r)) return;
            JsonDocument d; d.set(json); String error = validate(d);
            if (error.length()) { r->send(400, "text/plain", error); return; }
            String s; serializeJson(d, s);
            if (s.length() > maxConfigBytes) { r->send(413, "text/plain", "Ablauf zu gross"); return; }
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "Beschaeftigt, erneut versuchen"); return; }
            // NVS strings are limited to 4000 bytes including their terminator.
            const bool ok = store.putBytes("graph_v2", s.c_str(), s.length()) == s.length();
            if (ok) {
                if (store.isKey("config")) store.remove("config");
                clockSetup = clockSetup || config["time"]["server"] != d["time"]["server"] || config["time"]["timezone"] != d["time"]["timezone"];
                JsonDocument previousValues; variableSnapshot(previousValues); config.set(d); initializeVariables(previousValues); variablesDirty = true; winFields.clear(); winResult.clear(); inspectWin = false; winRequestState = "idle"; winRequestMessage = "Konfiguration geaendert; erneut abfragen"; if (doorEvents) xQueueReset(doorEvents); jobs.clear(); runtimeTraceCount = 0; manual = false; seen = false; boot = false; for (auto &t : timerAt) t = millis();
                schedulePrevious = 0; for (auto &key : scheduleHighWater) key = 0;
                for (auto &state : logicStates) state = LogicState{};
                for (auto &state : switchStates) state = -1;
                last = "Gespeichert";
            }
            xSemaphoreGive(mutex); r->send(ok ? 200 : 500, "text/plain", ok ? "Gespeichert" : "Ablauf konnte nicht im Flash gespeichert werden");
        });
        handler->setMethod(HTTP_POST); handler->setMaxContentLength(maxConfigBytes); server.addHandler(handler);
        server.on(AsyncURIMatcher::exact("/api/flows/run"), HTTP_POST, [this](AsyncWebServerRequest *r) {
            if (!auth(r)) return;
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "Beschaeftigt"); return; }
            bool enabled = config["enabled"] | false; if (enabled) manual = true;
            xSemaphoreGive(mutex); r->send(enabled ? 202 : 409, "text/plain", enabled ? "Manueller Trigger vorgemerkt" : "Ablauf ist deaktiviert");
        });
        server.on(AsyncURIMatcher::exact("/api/flows/status"), HTTP_GET, [this](AsyncWebServerRequest *r) {
            if (!auth(r)) return;
            if (xSemaphoreTake(mutex, pdMS_TO_TICKS(50)) != pdTRUE) { r->send(503, "text/plain", "Beschaeftigt"); return; }
            JsonDocument d; d["message"] = last; d["busValid"] = busValid; d["busAge"] = busAge; d["busMessage"] = busMessage; d["lastDoorEvent"] = lastDoorEvent; d["lostDoorEvents"] = lostDoorEvents.load(); d["queued"] = jobs.size(); d["variables"] = variables.as<JsonVariant>(); d["winFields"] = winFields.as<JsonVariant>();
            clockStatus(d); addRuntimeTrace(d); String s; serializeJson(d, s);
            xSemaphoreGive(mutex); r->send(200, "application/json", s);
        });
        xTaskCreate([](void *p) { auto self = static_cast<WledFlows*>(p); for (;;) { if (xSemaphoreTake(self->mutex, pdMS_TO_TICKS(50)) == pdTRUE) { self->tick(); xSemaphoreGive(self->mutex); } vTaskDelay(pdMS_TO_TICKS(25)); } }, "WledFlows", 10000, this, 1, nullptr);
    }
};
