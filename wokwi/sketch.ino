// SentinelDrive — Wokwi browser twin (Arduino-ESP32). Same MQTT contract as firmware/ (docs/mqtt-contract.md).
// Run on https://wokwi.com : new ESP32-S3 project → paste sketch.ino, diagram.json, libraries.txt.
// Broker: public EMQX. Dashboard: dashboard/index.html?broker=wss://broker.emqx.io:8084/mqtt&device=sd-wokwi
// Wokwi has no GPS part → route simulated in software. Potentiometer = MQ-7 CO level, slide switch = ignition.
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_MPU6050.h>
#include <DHTesp.h>

#define DEVICE "sd-wokwi"
#define HIST_MAX 80           // rows kept in the NVS ring (log every 5 s → last ~7 min; NVS is 20 kB)
#define BROKER "broker.emqx.io"
// pins (match diagram.json)
#define PIN_SDA 8
#define PIN_SCL 9
#define PIN_DHT 6
#define PIN_TRIG 15
#define PIN_ECHO 16
#define PIN_CO 1      // potentiometer
#define PIN_LDR 2     // photoresistor AO
#define PIN_PIR 5
#define PIN_IGN 7     // slide switch
#define PIN_BUZ 38
#define PIN_R 39
#define PIN_G 40
#define PIN_B 41
#define PIN_FAN 42
#define PIN_LIGHTS 21

WiFiClient net; PubSubClient mqtt(net); Preferences prefs, hist; Adafruit_MPU6050 mpu; DHTesp dht;   // hist = NVS ring buffer (flash) for history
String root = String("sentinel/") + DEVICE + "/";
struct { int telemetry_s = 2, idle_telemetry_s = 10, park_wake_s = 300; float crash_g = 3, brake_g = .45, co_ppm_max = 35, heat_c = 35, park_cm = 40, auto_lights_lux = 80, ai_min_score = .5; bool deep_sleep_enabled = false; } cfg;
struct { float temp = 24, hum = 45, co = 2, ax, ay, az = 1, g = 1, dist = 400, lux = 300, speed = 0, lat = 36.8065, lon = 10.1815; bool pir, occ, engine; } s;
bool armed = false, fanOn = false, lightsOn = false, buzOn = false; String led = "off";
unsigned long buzUntil = 0, lastPir = 0; unsigned long lastEv[8] = {0};

const char *MODES[] = {"ACTIVE", "IDLE", "PARKED", "ARMED"};
int mode() { return s.engine ? 0 : armed ? 3 : s.occ ? 1 : 2; }

void pub(const char *sfx, JsonDocument &d, bool retain = false) {
  String out; serializeJson(d, out); bool ok = mqtt.publish((root + sfx).c_str(), (const uint8_t *)out.c_str(), out.length(), retain);
  if (!ok) Serial.printf("[mqtt] publish %s FAILED (%u B)\n", sfx, out.length());
}
void setLed(String c) {
  led = c; analogWrite(PIN_R, c == "red" || c == "yellow" ? 255 : 0); analogWrite(PIN_G, c == "green" ? 255 : c == "yellow" ? 120 : 0); analogWrite(PIN_B, c == "blue" ? 255 : 0);
}
void buzzer(bool on, unsigned ms = 0) { buzOn = on; ledcWrite(PIN_BUZ, on ? 128 : 0); buzUntil = on && ms ? millis() + ms : 0; }   // 2.7 kHz PWM via LEDC (no tone() task)
void fan(bool on) { fanOn = on; digitalWrite(PIN_FAN, on); }
void lights(bool on) { lightsOn = on; digitalWrite(PIN_LIGHTS, on); }

void saveCfg() { prefs.putBytes("cfg", &cfg, sizeof(cfg)); }
void pubCfg() {
  JsonDocument d; d["telemetry_s"] = cfg.telemetry_s; d["idle_telemetry_s"] = cfg.idle_telemetry_s; d["park_wake_s"] = cfg.park_wake_s;
  d["crash_g"] = cfg.crash_g; d["brake_g"] = cfg.brake_g; d["co_ppm_max"] = cfg.co_ppm_max; d["heat_c"] = cfg.heat_c; d["park_cm"] = cfg.park_cm;
  d["auto_lights_lux"] = cfg.auto_lights_lux; d["ai_min_score"] = cfg.ai_min_score; d["deep_sleep_enabled"] = cfg.deep_sleep_enabled;
  d["wifi_ssid"] = "Wokwi-GUEST"; d["mqtt_uri"] = "mqtt://" BROKER; pub("config/state", d, true);
}
void event(int idx, const char *type, int sev, String msg) {
  if (millis() - lastEv[idx] < 10000 && lastEv[idx]) return; lastEv[idx] = millis();
  JsonDocument d; d["ts"] = time(nullptr); d["type"] = type; d["severity"] = sev; d["msg"] = msg; d["source"] = "device";
  d["data"]["lat"] = s.lat; d["data"]["lon"] = s.lon; pub("event", d); Serial.printf("[event] %s %s\n", type, msg.c_str());
}
void ack(JsonDocument &in, bool ok, const char *msg) { JsonDocument d; d["req_id"] = in["req_id"]; d["ok"] = ok; d["msg"] = msg; pub("ack", d); }

void onMsg(char *topic, byte *payload, unsigned len) {
  String t = String(topic).substring(root.length()); Serial.printf("[mqtt] rx %s (%u B)\n", t.c_str(), len); JsonDocument in; deserializeJson(in, (const char *)payload, len);   // const → ArduinoJson copies (payload buffer is reused by publish)
  if (t == "cmd") {
    String a = in["action"] | ""; JsonVariant v = in["value"]; bool on = v.is<bool>() ? v.as<bool>() : (v.as<float>() > 0);
    if (a == "buzzer") buzzer(on, v.is<int>() && v.as<int>() > 1 ? v.as<int>() : 0); else if (a == "led") { String c = v | "off"; if (c != "red" && c != "green" && c != "blue" && c != "yellow") c = "off"; setLed(c); }
    else if (a == "fan") fan(on); else if (a == "lights") lights(on); else if (a == "arm") armed = true; else if (a == "disarm") { armed = false; buzzer(false); }
    else if (a == "locate") { buzzer(true, 5000); lights(true); } else if (a == "snapshot") {} else { ack(in, false, "unknown action"); return; }
    ack(in, true, a.c_str());
  } else if (t == "config/set") {
    int bad = 0;   // same ranges as firmware/main/net.c CFG_NUM and edge/common.py CONFIG_LIMITS
    auto num = [&](const char *k, auto &field, float lo, float hi) {
      JsonVariant x = in[k]; if (x.isNull()) return;
      if (!x.is<float>() || x.is<bool>() || isnan(x.as<float>()) || x.as<float>() < lo || x.as<float>() > hi) { bad++; return; }
      field = x.as<float>();
    };
    num("telemetry_s", cfg.telemetry_s, 1, 3600); num("idle_telemetry_s", cfg.idle_telemetry_s, 5, 3600); num("park_wake_s", cfg.park_wake_s, 30, 86400);
    num("crash_g", cfg.crash_g, 1.5, 16); num("brake_g", cfg.brake_g, 0.2, 2); num("co_ppm_max", cfg.co_ppm_max, 5, 1000);
    num("heat_c", cfg.heat_c, 20, 60); num("park_cm", cfg.park_cm, 5, 300); num("auto_lights_lux", cfg.auto_lights_lux, 0, 2000);
    num("ai_min_score", cfg.ai_min_score, 0.05, 0.99);
    if (in["deep_sleep_enabled"].is<bool>()) cfg.deep_sleep_enabled = in["deep_sleep_enabled"].as<bool>();
    saveCfg(); pubCfg(); ack(in, !bad, bad ? "some values out of range" : "saved to NVS");
  } else if (t == "config/get") pubCfg();
  else if (t == "history/get") {
    JsonDocument d; d["req_id"] = in["req_id"]; d["chunk"] = 0; d["last"] = true;
    JsonArray cols = d["cols"].to<JsonArray>(); for (auto c : {"ts","temp","hum","co_ppm","g","dist_cm","lux","lat","lon","speed_kmh","occupancy","batt_v","power_mode"}) cols.add(c);
    JsonArray rows = d["rows"].to<JsonArray>();
    int n = hist.getUShort("n", 0), head = hist.getUShort("head", 0);
    for (int k = 0; k < n; k++) {
      int idx = (head - n + k + HIST_MAX) % HIST_MAX; String l = hist.getString(("r" + String(idx)).c_str(), "");
      if (!l.length()) continue; JsonArray r = rows.add<JsonArray>(); int st = 0;
      for (int i = 0; i <= (int)l.length(); i++) if (i == (int)l.length() || l[i] == ',') { String x = l.substring(st, i); if (isDigit(x[0]) || x[0] == '-') r.add(x.toDouble()); else r.add(x); st = i + 1; }
    }
    pub("history/data", d);
  } else if (t == "ai/list") { JsonDocument d; d["files"].add("(AI needs the real ESP32-S3 build)"); pub("ai/files", d); }
}

void connect() {
  while (!mqtt.connected()) {
    String will = "{\"online\":false}";
    String cid = String(DEVICE) + "-" + String((uint32_t)esp_random(), HEX);   // unique id: public broker
    if (mqtt.connect(cid.c_str(), (root + "status").c_str(), 1, true, will.c_str())) {
      Serial.println("[mqtt] connected to " BROKER);
      for (auto t : {"cmd", "config/set", "config/get", "history/get", "ai/list"}) { bool ok = mqtt.subscribe((root + t).c_str(), 1); Serial.printf("[mqtt] sub %s %s\n", t, ok ? "ok" : "FAIL"); }
      JsonDocument d; d["online"] = true; d["fw"] = "1.0.0-wokwi"; d["power_mode"] = MODES[mode()]; d["rssi"] = WiFi.RSSI(); pub("status", d, true); pubCfg();
    } else { Serial.printf("[mqtt] connect failed rc=%d\n", mqtt.state()); delay(1000); }
  }
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA); WiFi.begin("Wokwi-GUEST", "", 6);   // start radio first, init sensors while it associates
  pinMode(PIN_TRIG, OUTPUT); pinMode(PIN_ECHO, INPUT); pinMode(PIN_PIR, INPUT); pinMode(PIN_IGN, INPUT);
  ledcAttach(PIN_BUZ, 2700, 8);
  pinMode(PIN_FAN, OUTPUT); pinMode(PIN_LIGHTS, OUTPUT); pinMode(PIN_R, OUTPUT); pinMode(PIN_G, OUTPUT); pinMode(PIN_B, OUTPUT);
  prefs.begin("sentinel"); if (prefs.getBytesLength("cfg") == sizeof(cfg)) prefs.getBytes("cfg", &cfg, sizeof(cfg));
  hist.begin("hist");                                   // Wokwi default partitions have no FS → history in NVS
  Serial.printf("[boot] NVS history: %d rows\n", (int)hist.getUShort("n", 0));
  Wire.begin(PIN_SDA, PIN_SCL); bool imuOk = mpu.begin(); if (imuOk) mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
  Serial.printf("[boot] MPU6050 %s\n", imuOk ? "ok" : "NOT FOUND");
  dht.setup(PIN_DHT, DHTesp::DHT22);
  Serial.print("[boot] Wi-Fi"); while (WiFi.status() != WL_CONNECTED) { delay(250); Serial.print("."); }
  Serial.printf(" ok %s\n", WiFi.localIP().toString().c_str());
  configTime(0, 0, "pool.ntp.org");
  mqtt.setServer(BROKER, 1883); mqtt.setBufferSize(12288); mqtt.setCallback(onMsg);
  setLed("green");
}

unsigned long lastTx = 0, lastLog = 0, lastFull = 0; float prevSpeed = 0; float routeT = 0;
void loop() {
  if (!mqtt.connected()) connect(); mqtt.loop();
  if (buzUntil && millis() > buzUntil) buzzer(false);
  sensors_event_t a, gy, tmp; mpu.getEvent(&a, &gy, &tmp);
  s.ax = a.acceleration.x / 9.81; s.ay = a.acceleration.y / 9.81; s.az = a.acceleration.z / 9.81; s.g = sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
  if (s.g > cfg.crash_g) { event(0, "CRASH", 3, "impact " + String(s.g, 1) + " g"); buzzer(true, 3000); setLed("red"); }
  if (millis() - lastFull < 1000) { delay(100); return; }
  lastFull = millis();
  TempAndHumidity th = dht.getTempAndHumidity(); if (!isnan(th.temperature)) { s.temp = th.temperature; s.hum = th.humidity; }
  s.co = analogRead(PIN_CO) / 4095.0 * 200;                                   // pot → 0..200 ppm
  s.lux = analogRead(PIN_LDR) / 4095.0 * 1000;
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10); digitalWrite(PIN_TRIG, LOW); s.dist = pulseIn(PIN_ECHO, HIGH, 30000) / 58.0; if (s.dist == 0) s.dist = 400;
  s.pir = digitalRead(PIN_PIR); if (s.pir) lastPir = millis(); s.occ = millis() - lastPir < 60000;
  s.engine = digitalRead(PIN_IGN);
  float target = s.engine ? 45 + 15 * sin(millis() / 9000.0) : 0; prevSpeed = s.speed; s.speed += constrain(target - s.speed, -12, 12);
  routeT += s.speed / 3.6 / 60000.0; s.lat = 36.8065 + 0.006 * sin(routeT * 6.28); s.lon = 10.1815 + 0.008 * cos(routeT * 6.28) - 0.008;
  // events (same thresholds as firmware/main/events.c)
  if ((prevSpeed - s.speed) / 3.6 / 9.81 > cfg.brake_g) event(1, "HARSH_BRAKE", 1, "hard braking");
  if (s.co > cfg.co_ppm_max) { event(2, "CO_ALERT", 3, "CO " + String(s.co, 0) + " ppm"); fan(true); buzzer(true, 2000); }
  if (!s.engine && s.occ && s.temp > cfg.heat_c) { event(3, "HEATSTROKE_RISK", 3, "occupant in parked car at " + String(s.temp, 1) + " C"); fan(true); buzzer(true, 2000); setLed("red"); }
  if (armed && (s.pir || fabs(s.g - 1) > .15)) { event(4, "THEFT", 2, "intrusion while armed"); buzzer(true, 5000); lights(true); }
  if (s.speed < 8 && s.dist < cfg.park_cm) event(5, "PARK_PROXIMITY", 1, "obstacle at " + String(s.dist, 0) + " cm");
  if (s.engine) lights(s.lux < cfg.auto_lights_lux);
  int m = mode(); unsigned period = (m == 0 ? cfg.telemetry_s : cfg.idle_telemetry_s) * 1000UL;
  if (millis() - lastTx > period) {
    lastTx = millis(); JsonDocument d;
    d["ts"] = time(nullptr); d["temp"] = s.temp; d["hum"] = s.hum; d["co_ppm"] = s.co; d["ax"] = s.ax; d["ay"] = s.ay; d["az"] = s.az; d["g"] = s.g;
    d["dist_cm"] = s.dist; d["lux"] = s.lux; d["pir"] = s.pir; d["occupancy"] = s.occ; d["lat"] = s.lat; d["lon"] = s.lon; d["speed_kmh"] = s.speed;
    d["batt_v"] = s.engine ? 13.8 : 12.5; d["power_mode"] = MODES[m]; d["armed"] = armed; d["engine"] = s.engine; d["fan"] = fanOn; d["lights"] = lightsOn;
    d["buzzer"] = buzOn; d["led"] = led; d["rssi"] = WiFi.RSSI(); pub("telemetry", d);
  }
  if (millis() - lastLog > 5000) {
    lastLog = millis(); char row[160];
    snprintf(row, sizeof(row), "%ld,%.2f,%.1f,%.1f,%.3f,%d,%d,%.6f,%.6f,%.1f,%d,%.2f,%s", (long)time(nullptr), s.temp, s.hum, s.co, s.g, (int)s.dist, (int)s.lux, s.lat, s.lon, s.speed, s.occ, 12.6, MODES[m]);
    int head = hist.getUShort("head", 0), n = hist.getUShort("n", 0);
    hist.putString(("r" + String(head)).c_str(), row); hist.putUShort("head", (head + 1) % HIST_MAX); hist.putUShort("n", min(n + 1, HIST_MAX));
  }
}
