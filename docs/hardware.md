# Hardware — BOM & wiring

| # | Component | Role | Interface | ESP32-S3 pin |
|---|---|---|---|---|
| 1 | ESP32-S3-DevKitC-1 **N16R8** (16 MB flash, 8 MB PSRAM) | SoC, Wi-Fi, AI | — | — |
| 2 | MPU6050 | crash / harsh braking / theft motion, wake-up INT | I2C 400 kHz | SDA 8, SCL 9, INT 4 (RTC) |
| 3 | DHT22 | cabin temperature / humidity (heatstroke) | 1-wire | 6 |
| 4 | MQ-7 | carbon monoxide | analog (÷1.5 divider) | 1 (ADC1_CH0) |
| 5 | GL5528 LDR + 10 kΩ | ambient light → auto headlights | analog | 2 (ADC1_CH1) |
| 6 | 100 kΩ / 22 kΩ divider | car battery voltage | analog | 3 (ADC1_CH2) |
| 7 | HC-SR04 | rear parking distance | GPIO (echo via divider) | TRIG 15, ECHO 16 |
| 8 | HC-SR501 PIR | cabin occupancy, wake-up | GPIO | 5 (RTC) |
| 9 | PC817 opto + ACC line | ignition sense, wake-up | GPIO | 7 (RTC) |
| 10 | NEO-6M GPS | position, speed, time | UART1 9600 | RX 18, TX 17 |
| 11 | Active/passive buzzer | alarms | LEDC PWM 2.7 kHz | 38 |
| 12 | RGB LED (common cathode) | status | LEDC PWM | 39, 40, 41 |
| 13 | 5 V relay module | cabin fan / window motor | GPIO | 42 |
| 14 | MOSFET / relay | lights / hazard | GPIO | 21 |
| 15 | LM2596 12 V→5 V buck | power from car battery | — | — |
| opt | OV2640 camera | live capture for the AI pipeline | DVP | (stretch) |

Wireless: Wi-Fi 802.11n (car hotspot / home Wi-Fi when parked) → MQTT. Alexa via the edge bridge on the same LAN.
