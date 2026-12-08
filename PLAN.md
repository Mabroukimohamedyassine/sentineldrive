# SentinelDrive — Smart Vehicle Safety & Telematics Unit

> **Handoff document.** Any agent (or human) picking this project up must read this file first,
> then `docs/mqtt-contract.md`. Update the **Status tracker** at the bottom before stopping.

Mini-projet RT3 "Smart Devices" 2026-27 (INSAT). Brief: `Mini-projet-RT3-2026_27.pdf`.

---

## 1. Concept (one paragraph)

SentinelDrive is an ESP32-S3 box installed in a car. It reads cabin and motion sensors, detects
dangerous situations (crash, harsh braking, CO leak, **child/pet forgotten in a hot parked car**,
theft while parked, parking proximity), stores timestamped history in flash, and talks to the
owner over **MQTT**. It sleeps aggressively when the car is parked and wakes on motion.
An on-device **YOLO nano** model reads command images stored in flash (traffic signs / hand
signs → command). A laptop/Jetson-class **edge node** adds advanced computer vision
(driver drowsiness + distraction, forward-collision warning with object tracking and TTC, lane
departure) and fuses everything into a live **risk score**. Owner controls it from a web
dashboard or by voice through **Alexa**.

Target users: families (forgotten-child heatstroke kills ~40 children/yr in the US alone), fleet
operators (driver fatigue, crash reporting), young drivers' parents, car-sharing.

## 2. Rubric → feature mapping (what earns the points)

| Rubric item (PDF) | Pts | Where it is implemented |
|---|---|---|
| Acquisition capteurs + traitement | base | `firmware/main/sensors.c` (MPU6050, DHT22, MQ-7 analog, HC-SR04, LDR, PIR, GPS UART) + filtering/event detection `firmware/main/events.c`; twin in `simulator/` |
| Flash : paramètres + historique horodaté | base | NVS config `firmware/main/storage.c` (`cfg_*`), SPIFFS ring log `/spiffs/hist.csv`, images `/spiffs/img/*.jpg` |
| Communication à distance (actuel + historique + config) | base | MQTT topics in `docs/mqtt-contract.md`; `firmware/main/net.c`; dashboard `dashboard/` |
| Optimisation énergie | base | `firmware/main/power.c`: DFS + auto light-sleep (esp_pm), Wi-Fi modem sleep, deep sleep when parked w/ ext1 wake (PIR / MPU INT) + timer wake, adaptive telemetry period |
| A. Alexa | 1.25 | `edge/alexa_bridge.py` (local WeMo emulation → MQTT `cmd`), no cloud account needed |
| B. Plateforme matérielle | 1.25 | ESP32-S3-N16R8 (+ OV2640 optional), wiring in `docs/hardware.md` |
| C. VS Code + ESP-IDF | 1.75 | `firmware/` is a pure ESP-IDF v5.4 CMake project (builds in Docker too, see §6) |
| D. YOLO nano depuis image en flash | 1.75 | `firmware/main/ai_cmd.cpp` (ESP-DL `coco_detect` YOLO11n on ESP32-S3), MQTT `ai/infer {"file":"stop.jpg"}` → detect → map class→command → execute. PC twin + validation: `vision/command_ai.py` |
| Compte rendu (30%) | 20 | `docs/rapport/` (French, Mermaid diagrams: activity + sequence) |
| "Advanced CV" (user wish, bonus) | — | `vision/driver_cv.py` (PERCLOS, head pose, phone use), `vision/road_cv.py` (YOLO + ByteTrack, monocular distance, TTC, FCW, lane departure) |

## 3. Architecture

```
 ┌──────────────── Car ─────────────────┐            ┌──────────── Edge / Cloud ────────────┐
 │ ESP32-S3 "SentinelDrive"             │   Wi-Fi    │  Mosquitto broker (1883 TCP, 9001 WS)│
 │  sensors → events → MQTT pub ────────┼──────────► │        ▲         ▲          ▲        │
 │  NVS cfg, SPIFFS history + images    │ ◄──────────┼─ cmd   │         │          │        │
 │  YOLO11n (ESP-DL) on /spiffs/img/*   │            │  edge/fusion.py  vision/*   dashboard│
 │  deep/light sleep, wake on motion    │            │  (risk score)   (adv. CV)   (browser)│
 └──────────────────────────────────────┘            │  edge/alexa_bridge.py ◄── Amazon Echo│
   simulator/device_sim.py = same contract           └──────────────────────────────────────┘
```

Everything talks **only** through MQTT (contract = `docs/mqtt-contract.md`). So the real ESP32,
the Wokwi simulation (`wokwi/`) and the Python digital twin (`simulator/`) are interchangeable.

## 4. Repository layout

```
PLAN.md               ← you are here (handoff + status)
CLAUDE.md             ← short pointer for Claude agents
README.md             ← quick start
requirements.txt      ← Python deps (edge, sim, vision)
run_demo.ps1          ← starts broker + sim + fusion + dashboard server
broker/               ← docker-compose + mosquitto.conf (TCP 1883, WebSocket 9001)
docs/mqtt-contract.md ← THE contract (topics + JSON schemas)
docs/hardware.md      ← BOM + pin map
docs/rapport/         ← report (FR) + diagrams
simulator/            ← Python digital twin of the ESP32 (scenarios: drive, crash, hot-car, CO, theft)
edge/                 ← fusion/risk engine, Alexa bridge, shared MQTT helper
vision/               ← driver monitoring, road CV, YOLO command twin, test media
dashboard/            ← static web app (mqtt.js over WS, Chart.js, Leaflet)
firmware/             ← ESP-IDF v5.4 project for ESP32-S3
wokwi/                ← Arduino-flavoured twin for wokwi.com browser simulation
```

## 5. Key design decisions (do not re-litigate without reason)

1. **Device id** `sd-001`; topic root `sentinel/<id>/`. JSON payloads, UTF-8, `ts` = unix seconds.
2. **ESP32-S3** is required for YOLO (vector instructions + 8 MB PSRAM; YOLO11n int8 ≈ 2.8 MB
   weights + ~1.5 MB activations). Plain ESP32 runs everything except `ai_cmd`.
3. **ESP-DL `coco_detect` (YOLO11n, 80 COCO classes)** is used instead of training a custom model,
   so it works in 6 h. Command mapping (also in `vision/command_ai.py` `COMMAND_MAP`):
   `stop sign→STOP (buzzer+red LED)`, `traffic light→SLOW (yellow)`, `person→PEDESTRIAN_ALERT`,
   `cell phone→PHONE_WARNING`, `car/truck/bus→VEHICLE_AHEAD`, `dog/cat→PET_IN_CAR (vent fan)`,
   `bottle→DRINK_WARNING`, nothing→NONE. Optional stretch: custom hand-gesture YOLO trained on PC
   and quantised with esp-ppq (see §7 backlog).
4. **History**: CSV ring file on SPIFFS (max 2000 rows, rotates to `hist.old`), one row per sample
   when moving / per wake when parked. Remote query via `history/get` → chunked `history/data`.
5. **Power modes** (`power_mode` field): `ACTIVE` (driving, 1 s sampling, 2 s telemetry),
   `IDLE` (stopped engine, auto light-sleep, 30 s), `PARKED` (deep sleep, wake every
   `park_wake_s` (default 300 s) or on PIR/MPU interrupt), `ARMED` = PARKED + theft detection.
6. **Alexa** via local WeMo emulation (`fauxmo`-style, pure Python) — no AWS/Sinric account.
   Devices exposed: "car alarm", "car fan", "car locator" (horn+blink), "car lights".
7. **Dashboard** is a static page (no backend) — connects to `ws://<broker>:9001`.
8. Edge CV runs on PC GPU (RTX 4060 available) with Ultralytics YOLO11n; falls back to CPU.

## 6. How to run (dev machine, Windows)

```powershell
docker compose -f broker/docker-compose.yml up -d        # broker
python -m pip install -r requirements.txt
python simulator/device_sim.py --scenario tour            # digital twin (or flash the real board)
python edge/fusion.py                                     # risk engine
python -m http.server 8080 -d dashboard                   # open http://localhost:8080
python vision/road_cv.py --source vision/media/road.mp4   # advanced CV (webcam: --source 0)
python vision/driver_cv.py --source 0
python vision/command_ai.py --file stop.jpg               # PC twin of on-device YOLO
python edge/alexa_bridge.py                               # then "Alexa, discover devices"
```
Or simply `./run_demo.ps1`.

Firmware build without installing ESP-IDF:
```powershell
docker run --rm -v ${PWD}/firmware:/project -w /project espressif/idf:v5.4.1 idf.py set-target esp32s3 build
```
Flash from VS Code (ESP-IDF extension) → `ESP-IDF: Flash`, or `idf.py -p COMx flash monitor`.

## 7. Work breakdown & backlog (ordered by priority)

Phase 1 — Foundation (contract, broker, twin, dashboard) → makes the demo work end-to-end.
Phase 2 — Edge intelligence (fusion, advanced CV, Alexa).
Phase 3 — Firmware (ESP-IDF) feature-complete + compiles in Docker.
Phase 4 — Wokwi browser twin.
Phase 5 — Report (FR) + diagrams + power measurements.
Stretch — custom gesture YOLO → ESP-DL; OTA updates; TLS on MQTT; Grafana; OV2640 live capture
on the S3 feeding the same `ai_cmd` pipeline; CAN/OBD-II speed via ELM327.

## 8. Conventions for the next agent

- Never change a topic/field without updating `docs/mqtt-contract.md` **and** all producers/consumers
  (grep the topic string across `firmware/ simulator/ edge/ vision/ dashboard/ wokwi/`).
- Python ≥ 3.10, only deps in `requirements.txt`. Each script has `--broker` (default `localhost`) and `--device` (default `sd-001`).
- Keep the firmware buildable: run the Docker build after touching `firmware/`.
- Mark progress in the tracker below with date + one line.

---

## 9. Status tracker  (update before you stop!)

Legend: [x] done & verified · [~] written, not verified · [ ] todo

### Phase 1 — Foundation
- [x] `docs/mqtt-contract.md`
- [x] broker (docker compose, WS 9001) — container `sentinel-broker`
- [x] simulator digital twin with scenarios (tour, crash, hot_car, co_leak, theft, park, harsh_brake); `sim/scenario` live jump
- [x] dashboard — verified in browser: live KPIs/charts, risk gauge, events, scenario buttons, history fetch, AI infer (STOP), config form

### Phase 2 — Edge intelligence
- [x] `edge/fusion.py` risk engine + auto actions (verified: crash → risk 97 HIGH + alert/notify)
- [x] `vision/command_ai.py` YOLO command twin + test images (stop→STOP .94, bus/pedestrians→PEDESTRIAN_ALERT, empty→NONE)
- [x] `vision/road_cv.py` FCW/TTC/lane — verified on synthetic clip `vision/media/road.mp4` (~20 FPS CPU). TODO: try a real dash-cam video
- [~] `vision/driver_cv.py` drowsiness/distraction/phone — runs on still image; TODO calibrate thresholds on webcam (`--source 0 --show`)
- [~] `edge/alexa_bridge.py` — `--selftest` passes (SOAP→MQTT cmd); TODO test with a real Echo on the LAN

### Phase 3 — Firmware (ESP-IDF, ESP32-S3)
- [x] project skeleton, partitions (16 MB: app 7 MB, SPIFFS 8 MB), sdkconfig.defaults (PSRAM, PM, tickless idle)
- [x] sensors, events, storage (NVS + SPIFFS), MQTT, power, ai_cmd (ESP-DL coco_detect YOLO11n)
- [x] compiles in `espressif/idf:v5.4.1` Docker image (bin 5.2 MB, 26 % free; AI path confirmed in binary; storage.bin built)
- [ ] tested on real board — NEXT: flash ESP32-S3 N16R8, set Wi-Fi/broker in menuconfig, check sensor readings, measure sleep current

### Phase 4 — Wokwi twin
- [x] runs on wokwi.com (Claude in Chrome, unsaved project `wokwi.com/projects/new/esp32-s3`; saving needs a Wokwi sign-in by the user).
  Verified end-to-end over broker.emqx.io: boot, MPU6050, DHT22, HC-SR04, Wi-Fi (Wokwi-GUEST), telemetry;
  inbound cmd arm/locate/buzzer/disarm → ack; config/set → NVS + retained config/state + ack (persists across reboot);
  config/get; history/get → history/data from the NVS ring; armed + PIR "Simulate motion" → THEFT event on the broker.
  Dashboard: `dashboard/index.html?broker=wss://broker.emqx.io:8084/mqtt&device=sd-wokwi`.
  Gotchas (read before touching wokwi/):
  * Use Wokwi's DEFAULT partitions — a custom partitions.csv broke Wi-Fi. No FS there → history lives in an NVS ring (`hist` namespace, HIST_MAX rows).
  * `deserializeJson(in, (const char*)payload, len)` — with a non-const byte* ArduinoJson is zero-copy into PubSubClient's buffer, which the first publish inside the callback overwrites → corrupt 2nd publish → broker drops the link.
  * Chrome THROTTLES the Wokwi tab whenever its window is covered (even if `visibilityState` says visible): sim clock freezes, broker keepalive expires, LWT `{"online":false}` fires. Keep Chrome in front, or keep the page busy (a JS loop of `requestAnimationFrame`+`setTimeout`) while testing. Check the speed % next to the sim clock.
  * Wokwi fetch from localhost is blocked; to load files, set the Monaco models (`monaco.editor.getModels()`) via javascript or use the file-upload input. After editing, Stop → Start (Restart may reuse the old build).
  * Use the dashboard in the in-app browser, not a Chrome tab (switching tabs pauses Wokwi). HiveMQ public broker was flaky for inbound in this setup; EMQX works.
- [x] Demo build 1.1.0-wokwi (for the 8 Dec demo; Damergi allowed simulation, no board will be bought): SSD1306 OLED,
  brake button (interrupt) → HARSH_BRAKE, DHT22 on GPIO 17, calibrated LDR, offline event queue, 10 s exit delay after
  arming, deep sleep entry with ext1 (PIR/ignition) + timer wake configured (Wokwi's S3 ends the sleep with a watchdog reset, logged as wake=sleep-end; the real wake needs the board), parking assist only with the engine on, simulated driver
  slows to 5 km/h near an obstacle. YOLO for this board runs on the PC (`edge/ai_edge.py`, ONNX), same command map.
  `run_wokwi_demo.ps1` starts fusion + edge AI + dashboard. Guide: `wokwi/README.md`.

### Phase 5 — Report
- [x] full French report `docs/rapport/rapport.md` → `rapport.pdf` (29 p., 10 Mermaid diagrams, screenshots). Rebuild: `python docs/rapport/build_pdf.py` (needs `markdown` + Chrome; Mermaid from CDN).
  Authors: Mohamed Yassine Mabrouki, Talel Boussetta, Yosr Dhouib, Rayen Bchir.
- [ ] after real-board test: fill measured currents in §7.2 and remove the "à confirmer" note; add Echo test result.

### Phase 6 — Cloud (AWS) + GitHub
- [x] public repo https://github.com/Mabroukimohamedyassine/sentineldrive
- [x] `deploy/`: EC2 t3.micro eu-north-1, Docker Compose (Caddy auto-HTTPS on <ip>.sslip.io, Mosquitto with password_file+ACL — anonymous read-only, twin `sd-cloud`, fusion). AI in cloud = ONNX Runtime (`vision/models/yolo11n.onnx`, same results as torch).
  Live: https://51-20-54-223.sslip.io/?device=sd-cloud (IP changes if the instance is stopped/recreated). Verified: HTTPS cert, TCP 1883 + WSS 443, ACL, cmd/ack, ai/infer STOP 0.948, risk.
  `deploy/aws.sh up|down` (Git Bash OK). Passwords + SSH key live only in the user's local `deploy/.env.cloud` / `deploy/sentineldrive.pem` (git-ignored).

### Log
- 2026-11-29 — Project planned; plan written.
- 2026-11-29 — Phase 1+2 built & verified (twin, fusion, YOLO command twin, road CV, driver CV, Alexa bridge). torch is CPU-only (`pip install torch --index-url https://download.pytorch.org/whl/cu128` for GPU). Next: firmware.
- 2026-11-29 — Firmware written & builds in Docker; Wokwi twin written (untested); README, run_demo.ps1, docs/hardware.md, report skeleton. Remaining: Wokwi run, real board, webcam calibration of driver_cv, real Echo test, report prose. Stretch ideas in §7.
- 2026-11-29 — Wokwi twin verified end-to-end in Chrome on broker.emqx.io (see Phase 4 gotchas: zero-copy JSON bug fixed, NVS history, Chrome throttling). Next: report prose (Phase 5), then real board.
- 2026-11-29 — Pushed to GitHub (public), deployed on AWS EC2 (verified end-to-end), full FR report + PDF written. Remaining: real board + current measurements, Echo test.
- 2026-11-29 — Quality pass: dashboard XSS fixed (esc + test), vendored pinned JS, CSP/HSTS on Caddy; firmware cJSON acks, strict ai file/req_id, NULL/IO checks; config ranges shared (edge/common.py CONFIG_LIMITS ↔ net.c CFG_NUM ↔ wokwi num()); 60 pytest tests (units, contract drift, live-MQTT integration); GitHub Actions CI (tests+Mosquitto, ESP-IDF build, deploy build) green; cloud redeployed. Wokwi: new sketch compiles+boots, but Wokwi IoT gateway was down so its MQTT round-trip was not re-run. Run tests: `docker compose -f broker/docker-compose.yml up -d; pytest`.
- 2026-12-07 — Wokwi demo build (see Phase 4). Verified in Wokwi over broker.emqx.io: boot, CRASH, HARSH_BRAKE, CO_ALERT, HEATSTROKE_RISK, THEFT, PARK_PROXIMITY, auto lights, config/set → NVS → reboot persists, history/get, ai/infer stop.jpg → STOP → buzzer/LED cmds acked by the board, reboot ack + wake=reboot, deep-sleep entry (DEEP_SLEEP retained status). PARK_PROXIMITY now needs the engine on (firmware, twin and sketch).
