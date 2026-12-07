// SentinelDrive — Wokwi simulation of the ESP32-S3 box (Arduino-ESP32 3.x). Same MQTT contract as firmware/
// (docs/mqtt-contract.md), so the dashboard, the fusion engine and the edge AI work with it unchanged.
// Run: wokwi.com → new ESP32-S3 project → paste sketch.ino, diagram.json, libraries.txt (see wokwi/README.md).
// Broker: public EMQX (Wokwi-GUEST has Internet). Dashboard: ?broker=wss://broker.emqx.io:8084/mqtt&device=sd-wokwi
//
// Simulated inputs (click a part while the simulation runs):
//   MPU6050 sliders = shock / theft motion   DHT22 = cabin temperature   HC-SR04 = parking distance
//   potentiometer = MQ-7 CO level            photoresistor = ambient light   PIR "Simulate motion" = occupant / intruder
//   slide switch = ignition (engine ON/OFF)  push button = brake pedal (hard braking)
// Wokwi has no GPS part → position and speed are simulated in software along a loop in Tunis.
//
// Safety logic runs locally and never waits for the network: alarms work even when Wi-Fi/MQTT is down.
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <esp_sleep.h>

#define DEVICE "sd-wokwi"
#define FW "1.1.0-wokwi"
#define BROKER "broker.emqx.io"
#define HIST_MAX 80               // rows in the NVS ring (one row / 5 s → last ~7 min; NVS partition is 20 kB)
#define CPU_SCALING 0           // 1 = 240 MHz driving / 80 MHz parked (DFS). Off here: Wokwi Wi-Fi is unstable when the clock changes
#define SLEEP_AFTER_MS 30000UL    // PARKED/ARMED this long + deep_sleep_enabled → deep sleep (firmware: 120 s)
// pins (match diagram.json). Wake-up sources (PIR, ignition) are RTC GPIOs (0-21) so ext1 can watch them.
#define PIN_SDA 8
#define PIN_SCL 9
#define PIN_DHT 17
#define PIN_TRIG 15
#define PIN_ECHO 16
#define PIN_CO 1        // potentiometer standing in for the MQ-7 analog output
#define PIN_LDR 2       // photoresistor module AO
#define PIN_BRAKE 4     // push button to GND (brake pedal)
#define PIN_PIR 5
#define PIN_IGN 7       // slide switch (ignition)
#define PIN_BUZ 38
#define PIN_R 39
#define PIN_G 40
#define PIN_B 41
#define PIN_FAN 42
#define PIN_LIGHTS 21

WiFiClient net; PubSubClient mqtt(net); Preferences prefs, hist; Adafruit_MPU6050 mpu; DHT dht(PIN_DHT, DHT22);
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
String root = String("sentinel/") + DEVICE + "/";
struct Cfg { int telemetry_s = 2, idle_telemetry_s = 10, park_wake_s = 300; float crash_g = 3, brake_g = .45, co_ppm_max = 35, heat_c = 35, park_cm = 40, auto_lights_lux = 80, ai_min_score = .5; bool deep_sleep_enabled = false; } cfg;
struct { float temp = 24, hum = 45, co = 2, ax, ay, az = 1, g = 1, gyro = 0, dist = 400, lux = 300, speed = 0, lat = 36.8065, lon = 10.1815; bool pir, occ, engine; } s;
bool dhtOk = false, armed = false, fanOn = false, fanAuto = false, lightsOn = false, buzOn = false, imuOk = false, oledOk = false;
String led = "off", lastEvent = "-", wakeCause = "power-on";
unsigned long armedAt = 0, buzUntil = 0, alarmUntil = 0, lastPir = 0, parkedSince = 0, lastEv[8] = {0};
RTC_DATA_ATTR int bootCount = 0;                    // survives deep sleep (RTC slow memory)
String pending[6]; int nPending = 0;               // events raised while offline, sent on reconnect

const char *MODES[] = {"ACTIVE", "IDLE", "PARKED", "ARMED"};
int mode() { return s.engine ? 0 : armed ? 3 : s.occ ? 1 : 2; }
time_t nowTs() { time_t t = time(nullptr); return t > 1600000000 ? t : 0; }   // 0 until NTP has synced

bool pubRaw(const String &topic, const String &out, bool retain = false) {
  if (!mqtt.connected()) return false;
  bool ok = mqtt.publish(topic.c_str(), (const uint8_t *)out.c_str(), out.length(), retain);
  if (!ok) Serial.printf("[mqtt] publish %s FAILED (%u B)\n", topic.c_str(), out.length());
  return ok;
}
bool pub(const char *sfx, JsonDocument &d, bool retain = false) { String out; serializeJson(d, out); return pubRaw(root + sfx, out, retain); }

// ---------------- actuators ----------------
void rgb(const String &c) { analogWrite(PIN_R, c == "red" || c == "yellow" ? 255 : 0); analogWrite(PIN_G, c == "green" ? 255 : c == "yellow" ? 120 : 0); analogWrite(PIN_B, c == "blue" ? 255 : 0); }
void setLed(const String &c) { led = c; rgb(c); }
void alarmLed(unsigned ms) { setLed("red"); alarmUntil = millis() + ms; }          // red, then back to normal
void buzzer(bool on, unsigned ms = 0) { buzOn = on; ledcWrite(PIN_BUZ, on ? 128 : 0); buzUntil = on && ms ? millis() + ms : 0; }
void fan(bool on) { fanOn = on; digitalWrite(PIN_FAN, on); }
void lights(bool on) { lightsOn = on; digitalWrite(PIN_LIGHTS, on); }

// ---------------- config (NVS) ----------------
void saveCfg() { prefs.putBytes("cfg", &cfg, sizeof(cfg)); }
void pubCfg() {
  JsonDocument d; d["telemetry_s"] = cfg.telemetry_s; d["idle_telemetry_s"] = cfg.idle_telemetry_s; d["park_wake_s"] = cfg.park_wake_s;
  d["crash_g"] = cfg.crash_g; d["brake_g"] = cfg.brake_g; d["co_ppm_max"] = cfg.co_ppm_max; d["heat_c"] = cfg.heat_c; d["park_cm"] = cfg.park_cm;
  d["auto_lights_lux"] = cfg.auto_lights_lux; d["ai_min_score"] = cfg.ai_min_score; d["deep_sleep_enabled"] = cfg.deep_sleep_enabled;
  d["wifi_ssid"] = "Wokwi-GUEST"; d["mqtt_uri"] = "mqtt://" BROKER; pub("config/state", d, true);
}

// ---------------- events ----------------
void event(int idx, const char *type, int sev, const String &msg) {
  if (lastEv[idx] && millis() - lastEv[idx] < 10000) return; lastEv[idx] = millis();
  JsonDocument d; d["ts"] = nowTs(); d["type"] = type; d["severity"] = sev; d["msg"] = msg; d["source"] = "device";
  d["data"]["lat"] = s.lat; d["data"]["lon"] = s.lon; d["data"]["power_mode"] = MODES[mode()];
  String out; serializeJson(d, out);
  if (!pubRaw(root + "event", out) && nPending < 6) pending[nPending++] = out;   // keep it for when MQTT is back
  lastEvent = String(type) + " " + msg; Serial.printf("[event] %s (sev %d) %s\n", type, sev, msg.c_str());
}
void ack(JsonDocument &in, bool ok, const char *msg) { JsonDocument d; d["req_id"] = in["req_id"]; d["ok"] = ok; d["msg"] = msg; pub("ack", d); }

// ---------------- OLED ----------------
void drawOled(const char *banner = nullptr) {
  if (!oledOk) return;
  oled.clearDisplay(); oled.setTextColor(SSD1306_WHITE); oled.setTextSize(1); oled.setCursor(0, 0);
  if (banner) { oled.setTextSize(2); oled.println("DEEP"); oled.println("SLEEP"); oled.setTextSize(1); oled.println(banner); oled.display(); return; }
  char txt[200];   // redraw only when the text changed: a full frame is 1 KB of I2C, costly in simulation
  snprintf(txt, sizeof(txt), "%-7s %s%s|v %3.0f km/h  g %4.2f|T %4.1fC  H %3.0f%%|CO %3.0f ppm  d %3.0fcm|lux %4.0f  occ %s|fan%c lgt%c arm%c %s|%s",
           MODES[mode()], WiFi.status() == WL_CONNECTED ? "WiFi " : "---- ", mqtt.connected() ? "MQTT" : "----", s.speed, s.g, s.temp, s.hum,
           s.co, s.dist, s.lux, s.occ ? "YES" : "no", fanOn ? '+' : '-', lightsOn ? '+' : '-', armed ? '+' : '-', led.c_str(), lastEvent.substring(0, 21).c_str());
  static String shown; if (shown == txt) return; shown = txt;
  String body = String(txt); int cut = body.lastIndexOf('|'); String ev = body.substring(cut + 1); body = body.substring(0, cut); body.replace("|", "\n");
  oled.print(body);
  oled.fillRect(0, 48, 128, 16, SSD1306_WHITE); oled.setTextColor(SSD1306_BLACK); oled.setCursor(1, 52);
  oled.print(ev);
  oled.display();
}

// ---------------- deep sleep ----------------
void goSleep(const char *why) {
  Serial.printf("[power] deep sleep (%s), wake on PIR / ignition / timer %d s\n", why, cfg.park_wake_s);
  prefs.putBool("armed", armed); prefs.putBool("slept", true);
  JsonDocument d; d["online"] = false; d["power_mode"] = "DEEP_SLEEP"; d["reason"] = why; d["wake_in_s"] = cfg.park_wake_s; d["fw"] = FW;
  if (pub("status", d, true)) { mqtt.loop(); delay(150); mqtt.disconnect(); }
  buzzer(false); fan(false); lights(false); setLed("off");
  char b[64]; snprintf(b, sizeof(b), "wake: PIR, ignition\nor timer %d s\n(%s)", cfg.park_wake_s, why); drawOled(b);
  esp_sleep_enable_timer_wakeup((uint64_t)cfg.park_wake_s * 1000000ULL);
  esp_sleep_enable_ext1_wakeup((1ULL << PIN_PIR) | (1ULL << PIN_IGN), ESP_EXT1_WAKEUP_ANY_HIGH);
  Serial.flush(); esp_deep_sleep_start();
}

// ---------------- MQTT inbound ----------------
bool rebootReq = false, sleepReq = false;
volatile bool brakeReq = false;                 // set by the brake ISR, so a short click is never missed
void IRAM_ATTR onBrake() { brakeReq = true; }

// ---------------- guided scenarios (demo) ----------------
// A scenario replays scripted SENSOR values; everything after that (rules, alarms, actuators, MQTT) is the normal
// code path, so the demo shows the real reactions. NAN / -1 = "leave this input to the Wokwi part".
#define X NAN
struct Key { float t, temp, co, dist, lux, g; int8_t pir, eng, brake, act; };     // act: 1 = arm, 2 = disarm (once)
struct Step { float t; const char *text; };
struct Scn { const char *name, *label; float dur; const Key *k; int nk; const Step *st; int ns; };
const Key K_HOT[] = {{0, 27, X, X, X, X, 0, 0, -1, 0}, {2, X, X, X, X, X, 1, -1, -1, 0}, {3.5, 27, X, X, X, X, 0, -1, -1, 0},
                     {11, 42, X, X, X, X, -1, -1, -1, 0}, {14, 42, X, X, X, X, -1, -1, -1, 0}, {18, 28, X, X, X, X, -1, -1, -1, 0}};
const Step S_HOT[] = {{0, "Voiture garée au soleil, moteur coupé"}, {2, "Mouvement dans l'habitacle : un enfant est resté à bord"},
                      {4, "L'habitacle chauffe (DHT22)"}, {14, "Les parents reviennent, la température redescend"}};
const Key K_CO[] = {{0, X, 3, X, X, X, -1, 1, -1, 0}, {2.5, X, 3, X, X, X, -1, -1, -1, 0}, {8, X, 90, X, X, X, -1, -1, -1, 0},
                    {11, X, 90, X, X, X, -1, -1, -1, 0}, {16, X, 4, X, X, X, -1, -1, -1, 0}};
const Step S_CO[] = {{0, "Conduite normale, CO ~3 ppm"}, {2.5, "Fuite d'échappement : le CO monte (MQ-7)"}, {11, "Fenêtres ouvertes : le CO redescend"}};
const Key K_CRASH[] = {{0, X, X, X, X, 1, -1, 1, -1, 0}, {4.9, X, X, X, X, 1, -1, -1, -1, 0}, {5, X, X, X, X, 4.6, -1, -1, -1, 0},
                       {6.1, X, X, X, X, 4.6, -1, -1, -1, 0}, {6.4, X, X, X, X, 1, -1, 0, -1, 0}};
const Step S_CRASH[] = {{0, "Conduite en ville"}, {5, "Choc frontal : 4,6 g sur le MPU6050"}, {7, "Véhicule arrêté, alerte envoyée avec la position GPS"}};
const Key K_BRAKE[] = {{0, X, X, X, X, X, -1, 1, 0, 0}, {6, X, X, X, X, X, -1, -1, 1, 0}, {7.5, X, X, X, X, X, -1, -1, 0, 0}};
const Step S_BRAKE[] = {{0, "Conduite à ~45 km/h"}, {6, "Un piéton surgit : freinage d'urgence"}, {8, "Le véhicule repart"}};
const Key K_PARK[] = {{0, X, X, 300, X, X, -1, 1, -1, 0}, {3, X, X, 300, X, X, -1, -1, -1, 0}, {12, X, X, 15, X, X, -1, -1, -1, 0},
                      {17, X, X, 15, X, X, -1, -1, -1, 0}};
const Step S_PARK[] = {{0, "Arrivée au parking"}, {3, "Approche du mur (HC-SR04) : la voiture ralentit"}, {12, "Obstacle sous 40 cm : bips de l'aide au stationnement"}};
const Key K_THEFT[] = {{0, X, X, X, X, X, 0, 0, -1, 0}, {0.5, X, X, X, X, X, -1, -1, -1, 1}, {11.5, X, X, X, X, X, 1, -1, -1, 0},
                       {13, X, X, X, X, X, 0, -1, -1, 0}, {18, X, X, X, X, X, -1, -1, -1, 2}};
const Step S_THEFT[] = {{0, "Le conducteur quitte la voiture"}, {0.5, "Alarme armée : 10 s pour sortir (LED bleue)"},
                        {11.5, "Intrusion : mouvement dans l'habitacle"}, {18, "Le propriétaire désarme"}};
const Key K_NIGHT[] = {{0, X, X, X, 400, X, -1, 1, -1, 0}, {3, X, X, X, 400, X, -1, -1, -1, 0}, {9, X, X, X, 20, X, -1, -1, -1, 0},
                       {13, X, X, X, 20, X, -1, -1, -1, 0}};
const Step S_NIGHT[] = {{0, "Départ de jour"}, {3, "La nuit tombe : la luminosité baisse (LDR)"}, {8, "Sous 80 lux : feux allumés automatiquement"}};
#define SCN(n, l, d, k, s) {n, l, d, k, sizeof(k) / sizeof(Key), s, sizeof(s) / sizeof(Step)}
const Scn SCNS[] = {SCN("hot_car", "Enfant oublié", 19, K_HOT, S_HOT), SCN("co_leak", "Fuite de CO", 17, K_CO, S_CO),
                    SCN("crash", "Accident", 10, K_CRASH, S_CRASH), SCN("harsh_brake", "Freinage d'urgence", 10, K_BRAKE, S_BRAKE),
                    SCN("park", "Stationnement", 18, K_PARK, S_PARK), SCN("theft", "Vol", 20, K_THEFT, S_THEFT),
                    SCN("drive", "Conduite de nuit", 14, K_NIGHT, S_NIGHT)};
int scn = -1, scnStep = -1, scnAct = 0; unsigned long scnT0 = 0;
float scnT() { return (millis() - scnT0) / 1000.0; }
void pubScn(bool running) {
  JsonDocument d; d["name"] = scn >= 0 ? SCNS[scn].name : ""; d["running"] = running;
  if (scn >= 0) { d["label"] = SCNS[scn].label; d["t"] = scnT(); d["dur"] = SCNS[scn].dur; d["step"] = scnStep;
    JsonArray st = d["steps"].to<JsonArray>(); for (int i = 0; i < SCNS[scn].ns; i++) { JsonObject o = st.add<JsonObject>(); o["t"] = SCNS[scn].st[i].t; o["text"] = SCNS[scn].st[i].text; } }
  pub("scenario", d);
}
bool startScn(const String &name) {
  for (int i = 0; i < (int)(sizeof(SCNS) / sizeof(Scn)); i++) if (name == SCNS[i].name) {
    scn = i; scnStep = -1; scnAct = 0; scnT0 = millis(); lastPir = 0; s.occ = false; lastEv[0] = lastEv[1] = lastEv[2] = lastEv[3] = lastEv[4] = lastEv[5] = 0;   // re-arm event debounce
    Serial.printf("[scn] start %s (%.0f s)\n", name.c_str(), SCNS[i].dur); return true; }
  return false;
}
float chan(int ch, float t) {                            // linear interpolation of one float input; NAN = no override
  const Scn &c = SCNS[scn];
  auto f = [&](int i) -> float { const Key &k = c.k[i]; return ch == 0 ? k.temp : ch == 1 ? k.co : ch == 2 ? k.dist : ch == 3 ? k.lux : k.g; };
  int a = -1, b = -1;
  for (int i = 0; i < c.nk; i++) { if (isnan(f(i))) continue; if (c.k[i].t <= t) a = i; else { b = i; break; } }
  if (a < 0) return NAN; if (b < 0) return f(a);
  return f(a) + (f(b) - f(a)) * (t - c.k[a].t) / (c.k[b].t - c.k[a].t);
}
int ichan(int ch, float t) {                             // step input (PIR, ignition, brake): last value set; -1 = no override
  const Scn &c = SCNS[scn]; int v = -1;
  for (int i = 0; i < c.nk && c.k[i].t <= t; i++) { int x = ch == 0 ? c.k[i].pir : ch == 1 ? c.k[i].eng : c.k[i].brake; if (x >= 0) v = x; }
  return v;
}
void scnFast() { if (scn < 0) return; float g = chan(4, scnT()); if (!isnan(g)) { s.g = g; s.ax = 0; s.ay = 0; s.az = g; } }
void scnApply() {                                         // 1 Hz: inject the scripted sensor values
  if (scn < 0) return;
  const Scn &c = SCNS[scn]; float t = scnT();
  if (t > c.dur) { Serial.printf("[scn] end %s\n", c.name); scnStep = c.ns; lastPir = 0; s.occ = false; pubScn(false); scn = -1; lastTxForce(); return; }
  float v;
  if (!isnan(v = chan(0, t))) s.temp = v;
  if (!isnan(v = chan(1, t))) s.co = v;
  if (!isnan(v = chan(2, t))) s.dist = v;
  if (!isnan(v = chan(3, t))) s.lux = v;
  int p = ichan(0, t), e = ichan(1, t), br = ichan(2, t);
  if (p >= 0) { s.pir = p; if (p) { lastPir = millis(); s.occ = true; } }
  if (e >= 0) s.engine = e;
  if (br == 1) brakeReq = true;
  for (; scnAct < c.nk && c.k[scnAct].t <= t; scnAct++) {
    if (c.k[scnAct].act == 1) { armed = true; armedAt = millis(); prefs.putBool("armed", true); setLed("blue"); }
    if (c.k[scnAct].act == 2) { armed = false; prefs.putBool("armed", false); buzzer(false); lights(false); setLed("green"); }
  }
  int st = -1; for (int i = 0; i < c.ns; i++) if (c.st[i].t <= t) st = i;
  if (st != scnStep) { scnStep = st; lastEvent = String("SCN ") + c.name; Serial.printf("[scn] %s t=%.0f: %s\n", c.name, t, c.st[st].text); pubScn(true); }
}

void onMsg(char *topic, byte *payload, unsigned len) {
  String t = String(topic).substring(root.length()); Serial.printf("[mqtt] rx %s (%u B)\n", t.c_str(), len);
  JsonDocument in; deserializeJson(in, (const char *)payload, len);   // const → ArduinoJson copies (PubSubClient reuses the buffer on publish)
  if (t == "cmd") {
    String a = in["action"] | ""; JsonVariant v = in["value"]; bool on = v.is<bool>() ? v.as<bool>() : (v.as<float>() > 0);
    if (a == "buzzer") buzzer(on, v.is<int>() && v.as<int>() > 1 ? v.as<int>() : 0);
    else if (a == "led") { String c = v | "off"; if (c != "red" && c != "green" && c != "blue" && c != "yellow") c = "off"; setLed(c); alarmUntil = 0; }
    else if (a == "fan") { fan(on); fanAuto = false; } else if (a == "lights") lights(on);
    else if (a == "arm") { armed = true; armedAt = millis(); prefs.putBool("armed", true); setLed("blue"); Serial.println("[arm] armed, 10 s exit delay"); }
    else if (a == "disarm") { armed = false; prefs.putBool("armed", false); buzzer(false); lights(false); setLed("green"); }
    else if (a == "locate") { buzzer(true, 5000); lights(true); }
    else if (a == "snapshot") lastTxForce();
    else if (a == "sleep") sleepReq = true; else if (a == "reboot") rebootReq = true;
    else if (a == "scenario") {                         // demo: scripted sensor inputs, real reactions
      String n = v | ""; if (n == "stop") { if (scn >= 0) { scnStep = SCNS[scn].ns; pubScn(false); scn = -1; } }
      else if (!startScn(n)) { ack(in, false, "unknown scenario"); return; }
      lastTxForce(); }
    else { ack(in, false, "unknown action"); return; }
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
    Serial.printf("[cfg] saved to NVS (%d rejected)\n", bad);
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
    pub("history/data", d); Serial.printf("[hist] sent %d rows from NVS\n", n);
  } else if (t == "ai/list") {   // YOLO runs on the edge node in the simulation (edge/ai_edge.py); the real S3 runs it on-chip
    JsonDocument d; for (auto f : {"bus.jpg", "empty_road.jpg", "pedestrians.jpg", "stop.jpg"}) d["files"].add(f); pub("ai/files", d);
  }
}

// ---------------- network (never blocks the safety loop for long) ----------------
unsigned long lastTx = 0, lastTry = 0; bool wifiUp = false;
void lastTxForce() { lastTx = 0; }
void netTask() {
  bool up = WiFi.status() == WL_CONNECTED;
  if (up != wifiUp) { wifiUp = up; Serial.printf("[wifi] %s %s\n", up ? "connected" : "lost", up ? WiFi.localIP().toString().c_str() : ""); if (up) configTime(0, 0, "pool.ntp.org", "time.google.com"); }
  if (!up) return;                                     // the Wi-Fi driver reconnects by itself
  if (mqtt.connected()) { mqtt.loop(); return; }
  if (millis() - lastTry < 3000) return; lastTry = millis();
  String cid = String(DEVICE) + "-" + String((uint32_t)esp_random(), HEX);   // unique id on a public broker
  if (!mqtt.connect(cid.c_str(), (root + "status").c_str(), 1, true, "{\"online\":false}")) { Serial.printf("[mqtt] connect failed rc=%d, retry in 3 s\n", mqtt.state()); return; }
  Serial.println("[mqtt] connected to " BROKER);
  for (auto t : {"cmd", "config/set", "config/get", "history/get", "ai/list"}) mqtt.subscribe((root + t).c_str(), 1);
  JsonDocument d; d["online"] = true; d["fw"] = FW; d["power_mode"] = MODES[mode()]; d["rssi"] = WiFi.RSSI(); d["ip"] = WiFi.localIP().toString();
  d["uptime_s"] = millis() / 1000; d["boot"] = bootCount; d["wake"] = wakeCause; pub("status", d, true); pubCfg();
  for (int i = 0; i < nPending; i++) pubRaw(root + "event", pending[i]); if (nPending) Serial.printf("[mqtt] flushed %d offline events\n", nPending); nPending = 0;
}

// ---------------- setup ----------------
void setup() {
  Serial.begin(115200); bootCount++;
  WiFi.mode(WIFI_STA); WiFi.begin("Wokwi-GUEST", "", 6);   // radio first, sensors while it associates
  esp_sleep_wakeup_cause_t wc = esp_sleep_get_wakeup_cause();
  if (wc == ESP_SLEEP_WAKEUP_TIMER) wakeCause = "timer";
  else if (wc == ESP_SLEEP_WAKEUP_EXT1) { uint64_t m = esp_sleep_get_ext1_wakeup_status(); wakeCause = m & (1ULL << PIN_PIR) ? "pir" : m & (1ULL << PIN_IGN) ? "ignition" : "ext1"; }
  else if (esp_reset_reason() == ESP_RST_SW) wakeCause = "reboot";
  Serial.printf("\n[boot] SentinelDrive %s  boot #%d  wake=%s\n", FW, bootCount, wakeCause.c_str());
  pinMode(PIN_TRIG, OUTPUT); pinMode(PIN_ECHO, INPUT); pinMode(PIN_PIR, INPUT); pinMode(PIN_IGN, INPUT); pinMode(PIN_BRAKE, INPUT_PULLUP); attachInterrupt(digitalPinToInterrupt(PIN_BRAKE), onBrake, FALLING);
  ledcAttach(PIN_BUZ, 2700, 8);
  pinMode(PIN_FAN, OUTPUT); pinMode(PIN_LIGHTS, OUTPUT); pinMode(PIN_R, OUTPUT); pinMode(PIN_G, OUTPUT); pinMode(PIN_B, OUTPUT);
  prefs.begin("sentinel"); if (prefs.getBytesLength("cfg") == sizeof(cfg)) prefs.getBytes("cfg", &cfg, sizeof(cfg));
  armed = prefs.getBool("armed", false);
  if (prefs.getBool("slept", false)) { prefs.putBool("slept", false);
    if (wakeCause == "power-on") { wakeCause = "sleep-end";   // Wokwi's ESP32-S3 ends deep sleep with a watchdog reset
      Serial.println("[boot] back from deep sleep (Wokwi resets the S3 instead of a real wake; the board reports pir/ignition/timer)"); } }
  Serial.printf("[boot] NVS config: crash_g=%.1f heat_c=%.1f co_max=%.0f deep_sleep=%d armed=%d\n", cfg.crash_g, cfg.heat_c, cfg.co_ppm_max, cfg.deep_sleep_enabled, armed);
  hist.begin("hist");                                   // Wokwi default partitions have no FS → history ring in NVS
  Serial.printf("[boot] NVS history: %d rows\n", (int)hist.getUShort("n", 0));
  Wire.begin(PIN_SDA, PIN_SCL);
  imuOk = mpu.begin(); if (imuOk) mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  Serial.printf("[boot] MPU6050 %s, OLED %s\n", imuOk ? "ok" : "NOT FOUND", oledOk ? "ok" : "NOT FOUND");
  dht.begin();
  lastEvent = "boot: " + wakeCause; drawOled();
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);   // ≤ 10 s, then carry on offline
  if (WiFi.status() == WL_CONNECTED) {
    wifiUp = true; Serial.printf("[wifi] connected %s\n", WiFi.localIP().toString().c_str());
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    for (int i = 0; i < 20 && !nowTs(); i++) delay(200);
  } else Serial.println("[wifi] not connected yet: running offline, local alarms still active");
  mqtt.setServer(BROKER, 1883); mqtt.setBufferSize(12288); mqtt.setCallback(onMsg); mqtt.setSocketTimeout(5); mqtt.setKeepAlive(60);   // 60 s: a slowed-down simulation must not trip the broker keepalive
  setLed("green");
  if (armed && wakeCause == "pir") lastPir = millis();   // woken by the intruder → THEFT on the first loop
  else lastPir = 0;
}

// ---------------- loop ----------------
float lux() {   // photoresistor module: LDR (RL10 = 50 kΩ, gamma 0.7) on the low side of a 10 kΩ divider
  float v = analogReadMilliVolts(PIN_LDR) / 1000.0; if (v < 0.001) v = 0.001; if (v > 3.29) v = 3.29;
  float r = 10000.0 * v / (3.3 - v);
  float l = pow(50e3 * pow(10, 0.7) / r, 1 / 0.7);
  return pow(l / 0.405, 0.911);   // empirical correction measured against Wokwi's lux slider (76 → 76, 500 → 500)
}
unsigned long lastLog = 0, lastFull = 0, lastOled = 0; float prevSpeed = 0, routeT = 0;
void loop() {
  netTask();
  if (rebootReq) { for (int i = 0; i < 20; i++) { mqtt.loop(); delay(50); } mqtt.disconnect(); delay(200); ESP.restart(); }   // let the ack leave first
  if (sleepReq) goSleep("cmd");
  if (buzUntil && millis() > buzUntil) buzzer(false);
  if (alarmUntil && millis() > alarmUntil) { alarmUntil = 0; setLed(armed ? "blue" : "green"); }
  if (digitalRead(PIN_BRAKE) == LOW) brakeReq = true;
  // fast path (10 Hz): shock detection must not wait for the 1 s sampling
  if (imuOk) { sensors_event_t a, gy, tmp; mpu.getEvent(&a, &gy, &tmp);
    s.ax = a.acceleration.x / 9.81; s.ay = a.acceleration.y / 9.81; s.az = a.acceleration.z / 9.81; s.g = sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
    s.gyro = sqrt(gy.gyro.x * gy.gyro.x + gy.gyro.y * gy.gyro.y + gy.gyro.z * gy.gyro.z) * 57.3; }
  scnFast();
  if (s.g > cfg.crash_g) { event(0, "CRASH", 3, "impact " + String(s.g, 1) + " g"); buzzer(true, 3000); alarmLed(8000); }
  if (millis() - lastOled > 1000) { lastOled = millis(); drawOled(); }
  if (millis() - lastFull < 1000) { delay(100); return; }
  lastFull = millis();
  // 1 Hz sampling
  float tc = dht.readTemperature(), rh = dht.readHumidity(); dhtOk = !isnan(tc) && !isnan(rh); if (dhtOk) { s.temp = tc; s.hum = rh; }
  s.co = analogRead(PIN_CO) / 4095.0 * 200;                                    // pot → 0..200 ppm (MQ-7 stand-in)
  s.lux = lux();
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10); digitalWrite(PIN_TRIG, LOW); s.dist = pulseIn(PIN_ECHO, HIGH, 30000) / 58.0; if (s.dist == 0) s.dist = 400;
  s.pir = digitalRead(PIN_PIR); if (s.pir) lastPir = millis(); s.occ = lastPir && millis() - lastPir < 60000;
  bool wasEngine = s.engine; s.engine = digitalRead(PIN_IGN);
  scnApply();                                                                  // guided scenario overrides inputs, if one runs
  if (s.engine && !wasEngine) { lastEvent = "engine ON"; Serial.println("[ign] engine ON"); }
  if (!s.engine && wasEngine) { lastEvent = "engine OFF"; Serial.println("[ign] engine OFF"); lights(false); }
  // simulated speed (no GPS part in Wokwi): cruise 30..60 km/h with the engine on; the brake button decelerates hard
  float target = s.engine ? 45 + 15 * sin(millis() / 9000.0) : 0; prevSpeed = s.speed;
  if (s.engine && s.dist < 2 * cfg.park_cm) target = 5;                         // obstacle close: the driver manoeuvres at walking pace
  if (brakeReq && s.speed > 0) s.speed = max(0.f, s.speed - 28); else s.speed += constrain(target - s.speed, -8, 8);
  brakeReq = false;
  routeT += s.speed / 3.6 / 3000.0; s.lat = 36.8065 + 0.006 * sin(routeT * 6.28); s.lon = 10.1815 + 0.008 * cos(routeT * 6.28) - 0.008;
  // events (same rules and default thresholds as firmware/main/events.c)
  float decel = (prevSpeed - s.speed) / 3.6 / 9.81;                            // g, over 1 s
  if (decel > cfg.brake_g) { event(1, "HARSH_BRAKE", 1, String(decel, 2) + " g deceleration"); buzzer(true, 400); }
  bool coHigh = s.co > cfg.co_ppm_max, hot = !s.engine && s.occ && s.temp > cfg.heat_c;
  if (coHigh) { event(2, "CO_ALERT", 3, "CO " + String(s.co, 0) + " ppm"); fan(true); fanAuto = true; buzzer(true, 2000); alarmLed(3000); }
  if (hot) { event(3, "HEATSTROKE_RISK", 3, "occupant in parked car at " + String(s.temp, 1) + " C"); fan(true); fanAuto = true; buzzer(true, 2000); alarmLed(3000); }
  if (fanAuto && !coHigh && !hot) { fan(false); fanAuto = false; }               // automatic ventilation stops once safe
  bool exitDelay = armedAt && millis() - armedAt < 10000;   // 10 s to leave the car after arming
  if (armed && !exitDelay && (s.pir || (imuOk && fabs(s.g - 1) > .15))) { event(4, "THEFT", 2, s.pir ? "motion in cabin while armed" : "car moved while armed"); buzzer(true, 5000); lights(true); alarmLed(5000); }
  if (s.engine && s.speed < 8 && s.dist < cfg.park_cm) { event(5, "PARK_PROXIMITY", 1, "obstacle at " + String(s.dist, 0) + " cm"); if (!buzOn) buzzer(true, 150); }
  if (s.engine) lights(s.lux < cfg.auto_lights_lux);
  // energy: full speed only while driving; 80 MHz (lowest with Wi-Fi) otherwise; deep sleep when parked
  int m = mode(); int mhz = CPU_SCALING ? (m == 0 ? 240 : 80) : 240; if (getCpuFrequencyMhz() != mhz) { setCpuFrequencyMhz(mhz); Serial.printf("[power] %s: CPU %d MHz\n", MODES[m], mhz); }
  if (m >= 2) { if (!parkedSince) parkedSince = millis(); } else parkedSince = 0;
  if (cfg.deep_sleep_enabled && parkedSince && millis() - parkedSince > SLEEP_AFTER_MS && !buzOn) goSleep(MODES[m]);
  unsigned period = scn >= 0 ? 1000 : (m == 0 ? cfg.telemetry_s : cfg.idle_telemetry_s) * 1000UL;   // 1 Hz while a scenario plays
  if (!lastTx || millis() - lastTx > period) {
    lastTx = millis(); JsonDocument d;
    d["ts"] = nowTs(); d["temp"] = s.temp; d["hum"] = s.hum; d["co_ppm"] = s.co; d["ax"] = s.ax; d["ay"] = s.ay; d["az"] = s.az; d["g"] = s.g; d["gyro_dps"] = s.gyro;
    d["dist_cm"] = s.dist; d["lux"] = s.lux; d["pir"] = s.pir; d["occupancy"] = s.occ; d["lat"] = s.lat; d["lon"] = s.lon; d["speed_kmh"] = s.speed;
    d["batt_v"] = s.engine ? 13.8 : 12.5; d["power_mode"] = MODES[m]; d["armed"] = armed; d["engine"] = s.engine; d["fan"] = fanOn; d["lights"] = lightsOn;
    d["buzzer"] = buzOn; d["led"] = led; d["rssi"] = WiFi.RSSI(); d["heap"] = ESP.getFreeHeap(); d["cpu_mhz"] = getCpuFrequencyMhz(); d["uptime_s"] = millis() / 1000;
    if (scn >= 0) { d["scenario"] = SCNS[scn].name; d["scn_t"] = scnT(); }
    pub("telemetry", d);
  }
  static unsigned long lastState = 0;
  if (millis() - lastState > 10000) { lastState = millis();
    Serial.printf("[state] %s v=%.0fkm/h g=%.2f T=%.1fC%s H=%.0f%% CO=%.0fppm d=%.0fcm lux=%.0f occ=%d fan=%d lights=%d armed=%d net=%s\n", MODES[m], s.speed, s.g, s.temp, dhtOk ? "" : "(DHT?)", s.hum, s.co, s.dist, s.lux, s.occ, fanOn, lightsOn, armed, mqtt.connected() ? "mqtt" : wifiUp ? "wifi" : "offline"); }
  if (millis() - lastLog > 5000) {   // timestamped history in flash (NVS ring)
    lastLog = millis(); char row[160];
    snprintf(row, sizeof(row), "%ld,%.2f,%.1f,%.1f,%.3f,%d,%d,%.6f,%.6f,%.1f,%d,%.2f,%s", (long)nowTs(), s.temp, s.hum, s.co, s.g, (int)s.dist, (int)s.lux, s.lat, s.lon, s.speed, s.occ, s.engine ? 13.8 : 12.5, MODES[m]);
    int head = hist.getUShort("head", 0), n = hist.getUShort("n", 0);
    hist.putString(("r" + String(head)).c_str(), row); hist.putUShort("head", (head + 1) % HIST_MAX); hist.putUShort("n", min(n + 1, HIST_MAX));
  }
}
