# SentinelDrive on Wokwi (hardware-free demo)

The professor allowed the demo in simulation. `sketch.ino` runs on a simulated **ESP32-S3-DevKitC-1** with the
same sensors and actuators as the real box, and speaks the same MQTT contract (`docs/mqtt-contract.md`) as the
ESP-IDF firmware. The dashboard, the fusion engine and the edge AI therefore work with it unchanged
(device id `sd-wokwi`, public broker `broker.emqx.io`).

## Open it
1. wokwi.com → sign in → open the saved project, or create a new **ESP32-S3** project and upload the three files
   `sketch.ino`, `diagram.json`, `libraries.txt` (editor tab menu ▾ → *Upload file(s)*; if a file already exists,
   open it, select all, paste).
2. Press ▶. The **first compile takes 1-2 minutes** on the free plan: start it before the professor arrives.
3. On the PC, from the repo root: `./run_wokwi_demo.ps1` (fusion + edge AI + dashboard on
   http://localhost:8080/?broker=wss://broker.emqx.io:8084/mqtt&device=sd-wokwi).

Keep the Wokwi tab **visible**. Chrome slows hidden tabs down, the simulated clock (top right, with a % speed)
drops, and the dashboard shows the device as offline. Watching the dashboard in a second window, side by side,
works fine.

The launcher runs the three Python parts in the background and streams their logs into the same window, one
colour per part. Ctrl+C stops all of them.

## Guided scenarios and the AI panel
- **Decision chain** card on the dashboard: the buttons *Enfant oublié*, *Fuite de CO*, *Accident*, *Freinage
  brusque*, *Stationnement*, *Vol*, *Nuit* send the `scenario` command. The sketch then replays scripted sensor
  values for 15-30 s (OLED shows `SCN <name>`, real LEDs, buzzer and relay react). On screen, the sensor values
  count up, the matching rule turns red and animated wires light the actuators. *Stop* ends it early.
- **AI panel**: pick a stored image or add your own (button or drag and drop). The edge node runs YOLO11n
  (ONNX Runtime) on the PC, draws the boxes, maps classes to a command and sends it to the board, which acks.
- `python vision/yolo_detect.py vision/images/bus.jpg --show` runs the same model alone (ultralytics) and
  saves `<name>_yolo.jpg`: use it if the professor asks to see YOLO itself.

## What each part stands for

| Wokwi part | Real part | Pin | Click it during the simulation to... |
|---|---|---|---|
| MPU6050 | MPU6050 (GY-521) | I2C 8/9 | move the acceleration sliders above 3 g → **CRASH**; any motion while armed → **THEFT** |
| DHT22 | DHT22 | 17 (GPIO 6 does not work in Wokwi's DHT model) | raise the temperature → **HEATSTROKE_RISK** (engine off + occupant) |
| HC-SR04 | HC-SR04 | 15/16 | set the distance below 40 cm → **PARK_PROXIMITY** (engine on, speed under 8 km/h) |
| Potentiometer | MQ-7 analog output | 1 | turn it past ~18 % (35 ppm) → **CO_ALERT**, fan relay ON |
| Photoresistor | LDR GL5528 | 2 | lower the lux with the engine on → headlights ON |
| PIR | HC-SR501 | 5 (RTC, wake source) | *Simulate motion* → occupant / intruder (**THEFT** only 10 s after arming: exit delay); wakes the board from deep sleep |
| Slide switch | ignition (PC817 opto in the real car) | 7 (RTC, wake source) | engine ON = `ACTIVE` mode + simulated speed; OFF = `IDLE` / `PARKED` |
| Red push button (key **b**) | brake pedal | 4 | press while driving → **HARSH_BRAKE** (read by an interrupt, so a short click counts) |
| SSD1306 OLED | (local display) | I2C 0x3C | shows mode, Wi-Fi/MQTT, readings, last event (redrawn at most once a second, only on change) |
| Buzzer, RGB LED, relay, white LED | buzzer, status LED, fan relay, headlights | 38 / 39-41 / 42 / 21 | outputs |

## Differences from the real board (say them if asked)
- **No GPS part in Wokwi**: position and speed are simulated along a loop in Tunis while the engine is on.
- **YOLO runs on the edge node** (`edge/ai_edge.py`, same YOLO11n model and class → command map as
  `firmware/main/ai_cmd.cpp`). On the real ESP32-S3 N16R8 it runs on-chip with ESP-DL; Wokwi cannot run ESP-DL
  models. The command still comes back to the board as `cmd` messages (buzzer, LED, fan).
- **History lives in NVS** (ring of 80 rows): Wokwi's default partition table has no SPIFFS. The firmware uses a
  CSV file on SPIFFS.
- **Deep sleep**: entering it is real (retained `DEEP_SLEEP` status, OLED banner, ext1 wake on PIR or ignition and a
  timer wake after `park_wake_s` are configured). It triggers after 30 s `PARKED` when `deep_sleep_enabled` is true
  (120 s in the firmware), or with the dashboard's *Deep sleep* button. **Wokwi's ESP32-S3 does not stay asleep**: a
  few seconds later it resets through the watchdog (`rst:0x8 TG1WDT_SYS_RST`) instead of a real ext1/timer wake.
  The sketch notices it (an NVS flag) and logs `wake=sleep-end`. The PIR wake itself needs the real board.
- CPU frequency scaling (240 → 80 MHz when parked) is in the code but off (`CPU_SCALING 0`): Wokwi's Wi-Fi
  model became unstable when the clock changed.

## Troubleshooting
- *WiFi Error: Connection to IoT Gateway failed* (icon next to the Pause button): the network cannot reach Wokwi's
  gateway. The board keeps working offline (OLED, LEDs, buzzer, all alarms). Retry with Stop → Play, or switch to
  a phone hotspot.
- The photoresistor reading is corrected empirically (Wokwi's LDR curve does not match the datasheet formula),
  so the lux shown follows the slider closely.
- After editing the code, use **Stop then Play**: *Restart* can reuse the old build.
- The dashboard says *offline* while Wokwi runs: the Wokwi tab is hidden or the sim speed is very low. Bring it
  to the front.
