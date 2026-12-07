# MQTT contract — SentinelDrive

Root: `sentinel/<device_id>/` (default device `sd-001`). Payloads are JSON objects. `ts` = unix seconds (float allowed).
QoS 0 for telemetry/vision, QoS 1 for events/config/cmd/ai. "R" = retained.

## Device → world

| Topic | R | QoS | Payload |
|---|---|---|---|
| `status` | R | 1 | `{"online":true,"fw":"1.0.0","uptime_s":123,"power_mode":"ACTIVE","ip":"..","rssi":-60}`. LWT = `{"online":false}` |
| `telemetry` | | 0 | see below |
| `event` | | 1 | `{"ts":..,"type":"CRASH","severity":3,"msg":"..","data":{..}}` |
| `config/state` | R | 1 | full config object (see below) |
| `history/data` | | 1 | `{"req_id":"..","chunk":0,"last":true,"rows":[[ts,temp,hum,co,g,dist,lux,lat,lon,speed,occ,batt,mode],...],"cols":[...]}` |
| `ai/result` | | 1 | `{"req_id":"..","file":"stop.jpg","detections":[{"cls":"stop sign","score":0.91,"box":[x,y,w,h]}],"command":"STOP","executed":true,"latency_ms":712}` |
| `ack` | | 1 | `{"req_id":"..","ok":true,"msg":".."}` reply to `cmd` |

### telemetry
```json
{"ts":1764400000,"temp":24.5,"hum":41.0,"co_ppm":3.2,"ax":0.01,"ay":-0.02,"az":1.0,"g":1.0,
 "gyro_dps":2.1,"dist_cm":180,"lux":320,"pir":false,"occupancy":true,"lat":36.8065,"lon":10.1815,
 "speed_kmh":42.0,"heading":90,"batt_v":12.4,"power_mode":"ACTIVE","armed":false,"engine":true,
 "fan":false,"lights":false,"rssi":-61,"heap":182000}
```

### event types
| type | trigger (default thresholds, configurable) | severity |
|---|---|---|
| `CRASH` | `g > crash_g` (3.0 g) | 3 |
| `HARSH_BRAKE` | longitudinal decel > `brake_g` (0.45 g) | 1 |
| `CO_ALERT` | `co_ppm > co_ppm_max` (35) | 3 |
| `HEATSTROKE_RISK` | engine off & occupancy & `temp > heat_c` (35) | 3 |
| `THEFT` | armed & (pir or g deviation > 0.15 g) | 2 |
| `PARK_PROXIMITY` | speed < 8 & `dist_cm < park_cm` (40) | 1 |
| `LOW_BATTERY` | `batt_v < 11.6` | 1 |
| `AI_COMMAND` | result of ai/infer executed | 1 |
| `DROWSY` / `DISTRACTED` / `FCW` / `LANE_DEPARTURE` | emitted by edge vision (source:"edge") | 2–3 |

## World → device

| Topic | Payload | Effect |
|---|---|---|
| `cmd` | `{"req_id":"..","action":"buzzer","value":true}` | actions: `buzzer`(bool or ms), `led`(`"red"/"green"/"blue"/"yellow"/"off"`), `fan`(bool), `lights`(bool), `arm`, `disarm`, `locate` (horn+blink 5 s), `engine`(bool, twin only), `sleep`, `reboot`, `snapshot` (force telemetry), `scenario` (Wokwi only: value `hot_car`/`co_leak`/`crash`/`harsh_brake`/`park`/`theft`/`drive`/`stop`, replays scripted sensor inputs; the board then publishes `scenario` `{"name","label","running","t","dur","step","steps":[{"t","text"}]}` and adds `scenario`/`scn_t` to telemetry) |
| `config/set` | partial config object | merged, validated, persisted to NVS, republishes `config/state` |
| `config/get` | `{}` | republishes `config/state` |
| `history/get` | `{"req_id":"..","from":ts,"to":ts,"limit":500}` | replies on `history/data` (chunks of ≤ 100 rows) |
| `ai/infer` | `{"req_id":"..","file":"stop.jpg"}` | runs YOLO on `/spiffs/img/<file>` and executes the mapped command ; the edge node (`edge/ai_edge.py`) and the twin also accept `"image_b64"` (a JPEG uploaded from the dashboard, ≤ 1.5 MB) and add `img_w`, `img_h`, `preview_b64` and a per-detection `command` to `ai/result` |
| `ai/list` | `{}` | replies `ai/files` `{"files":["stop.jpg",...]}` |

### config object
```json
{"telemetry_s":2,"idle_telemetry_s":30,"park_wake_s":300,"crash_g":3.0,"brake_g":0.45,
 "co_ppm_max":35,"heat_c":35,"park_cm":40,"auto_lights_lux":80,"wifi_ssid":"..","mqtt_uri":"mqtt://192.168.1.10",
 "ai_min_score":0.5,"deep_sleep_enabled":true}
```
(`wifi_pass` is write-only: accepted by `config/set`, never echoed.)

## Edge → world

| Topic | Producer | Payload |
|---|---|---|
| `vision/driver` | `vision/driver_cv.py` | `{"ts":..,"face":true,"perclos":0.12,"eyes_closed":false,"yaw":5,"pitch":-3,"looking_away":false,"phone":false,"drowsy":false,"distracted":false,"fps":24}` |
| `vision/road` | `vision/road_cv.py` | `{"ts":..,"objects":[{"id":3,"cls":"car","dist_m":14.2,"ttc_s":3.1,"in_path":true}],"fcw":false,"lane_offset":-0.12,"lane_departure":false,"fps":30}` |
| `risk` | `edge/fusion.py` | `{"ts":..,"score":37,"level":"MEDIUM","factors":{"drowsy":20,"speed":10,...},"advice":".."}` |
| `vision/frame` | either CV script (optional, `--publish-frames`) | `{"src":"road","jpg_b64":"..."}` small 320 px preview for the dashboard |
