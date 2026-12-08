# SentinelDrive — Smart Vehicle Safety & Telematics Unit (ESP32-S3)

[![CI](https://github.com/Mabroukimohamedyassine/sentineldrive/actions/workflows/ci.yml/badge.svg)](https://github.com/Mabroukimohamedyassine/sentineldrive/actions/workflows/ci.yml)

Mini-projet RT3 Smart Devices 2026-27. **Start with [PLAN.md](PLAN.md)** (architecture, decisions, status).

**Authors (INSAT RT3, 2026-27):** Mohamed Yassine Mabrouki · Talel Boussetta · Yosr Dhouib · Rayen Bchir
Full report (FR): [docs/rapport/rapport.md](docs/rapport/rapport.md) · PDF: [docs/rapport/rapport.pdf](docs/rapport/rapport.pdf)

| Part | Path | What it does |
|---|---|---|
| Firmware | `firmware/` | ESP-IDF v5.4, ESP32-S3: sensors, NVS + SPIFFS, MQTT, deep/light sleep, YOLO11n on images in flash |
| Digital twin | `simulator/` | Same MQTT behaviour as the board, with scenarios (crash, forgotten child, CO, theft…) |
| Edge brain | `edge/` | Risk-score fusion + auto actions, Alexa bridge, YOLO edge node for the Wokwi board |
| Advanced CV | `vision/` | Driver drowsiness/distraction, road FCW/TTC/lane, YOLO command twin |
| Dashboard | `dashboard/` | Live web console over MQTT/WebSocket |
| Wokwi | `wokwi/` | Browser simulation of the hardware |
| Cloud | `deploy/` | AWS EC2 stack: HTTPS dashboard, authenticated Mosquitto, twin, fusion, ONNX YOLO |

## Quick start
```powershell
python -m pip install -r requirements.txt
./run_demo.ps1
```
Dashboard: http://localhost:8080 — buttons under "Simulation" trigger scenarios.

## Demo without hardware (Wokwi)
The demo for the professor runs the board in [Wokwi](https://wokwi.com) (see [wokwi/README.md](wokwi/README.md)):
the ESP32-S3 sketch talks to the public broker `broker.emqx.io` as device `sd-wokwi`, and the PC runs the rest.
```powershell
./run_wokwi_demo.ps1     # fusion + YOLO edge node (edge/ai_edge.py) + dashboard, opened on sd-wokwi
```

## Firmware
```powershell
docker run --rm -v ${PWD}/firmware:/project -w /project espressif/idf:v5.4.1 idf.py set-target esp32s3 build
```
Or VS Code + ESP-IDF extension: open `firmware/`, set target esp32s3, `menuconfig` → SentinelDrive (Wi-Fi, broker), Build/Flash/Monitor.
`idf.py -p COM5 flash` also flashes the `storage` SPIFFS partition (command images from `firmware/spiffs_image/img`).

## Cloud (AWS)
`deploy/` runs broker + dashboard + digital twin + fusion on one EC2 t3.micro (Docker Compose, Caddy auto-HTTPS via sslip.io).
Anonymous MQTT clients are read-only; `operator` (dashboard/fusion) and `device` (boards) need the generated passwords.
```bash
cd deploy && ./aws.sh up      # prints the URL; passwords saved to deploy/.env.cloud (git-ignored)
./aws.sh down                 # deletes everything
```

## Tests & CI
```bash
docker compose -f broker/docker-compose.yml up -d      # integration tests need a local broker
pip install -r requirements-ci.txt && pytest            # 60 tests: units, contract drift, live MQTT
```
GitHub Actions runs lint + tests (with Mosquitto), the ESP-IDF firmware build and the cloud-stack build on every push.
