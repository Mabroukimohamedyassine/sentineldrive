// SentinelDrive — shared types, pin map and module APIs.  Contract: docs/mqtt-contract.md
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "sdkconfig.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FW_VERSION "1.0.0"

// ---------------- Pin map (ESP32-S3-DevKitC-1 N16R8) — see docs/hardware.md
#define PIN_I2C_SDA      GPIO_NUM_8    // MPU6050
#define PIN_I2C_SCL      GPIO_NUM_9
#define PIN_MPU_INT      GPIO_NUM_4    // RTC GPIO → deep-sleep wake (motion)
#define PIN_PIR          GPIO_NUM_5    // RTC GPIO → deep-sleep wake (cabin presence)
#define PIN_IGNITION     GPIO_NUM_7    // RTC GPIO, ACC line through opto-coupler (HIGH = engine on)
#define PIN_DHT22        GPIO_NUM_6
#define PIN_US_TRIG      GPIO_NUM_15   // HC-SR04
#define PIN_US_ECHO      GPIO_NUM_16   // via 5V→3V3 divider
#define PIN_MQ7_ADC      GPIO_NUM_1    // ADC1_CH0  MQ-7 CO sensor AOUT
#define PIN_LDR_ADC      GPIO_NUM_2    // ADC1_CH1  LDR divider
#define PIN_BATT_ADC     GPIO_NUM_3    // ADC1_CH2  12V → 100k/22k divider
#define PIN_GPS_RX       GPIO_NUM_18   // NEO-6M TX → ESP RX
#define PIN_GPS_TX       GPIO_NUM_17
#define PIN_BUZZER       GPIO_NUM_38
#define PIN_LED_R        GPIO_NUM_39
#define PIN_LED_G        GPIO_NUM_40
#define PIN_LED_B        GPIO_NUM_41
#define PIN_FAN_RELAY    GPIO_NUM_42
#define PIN_LIGHTS       GPIO_NUM_21

// ---------------- Data
typedef enum { PM_ACTIVE = 0, PM_IDLE, PM_PARKED, PM_ARMED } power_mode_t;
extern const char *POWER_MODE_STR[];

typedef struct {
    double ts;
    float temp, hum, co_ppm;
    float ax, ay, az, g, gyro_dps;
    float dist_cm, lux, batt_v;
    bool pir, occupancy, engine;
    double lat, lon;
    float speed_kmh, heading;
    bool gps_fix;
} sensor_data_t;

typedef struct {
    uint16_t telemetry_s, idle_telemetry_s, park_wake_s;
    float crash_g, brake_g, co_ppm_max, heat_c, park_cm, auto_lights_lux, ai_min_score;
    bool deep_sleep_enabled;
    char wifi_ssid[33], wifi_pass[65], mqtt_uri[96];
} app_config_t;

typedef struct {
    bool armed, fan, lights, buzzer;
    char led[8];
    power_mode_t mode;
} app_state_t;

extern app_config_t g_cfg;
extern app_state_t g_state;
extern sensor_data_t g_sens;

// ---------------- storage.c  (NVS + SPIFFS)
void storage_init(void);
void cfg_defaults(app_config_t *c);
void cfg_load(void);
bool cfg_save(void);
bool hist_append(const sensor_data_t *s, power_mode_t m);
// iterate history rows in [from,to]; cb returns false to stop. returns rows visited
typedef bool (*hist_cb_t)(const char *csv_row, void *ctx);
int hist_query(double from, double to, int limit, hist_cb_t cb, void *ctx);
int img_list(char names[][48], int max);

// ---------------- sensors.c
void sensors_init(void);
void sensors_read(sensor_data_t *out, bool fast_only);
void mpu_enable_motion_wakeup(float threshold_g);

// ---------------- actuators.c
void act_init(void);
void act_buzzer(bool on, uint32_t ms);
void act_led(const char *color);
void act_fan(bool on);
void act_lights(bool on);
void act_locate(void);

// ---------------- events.c
void events_check(const sensor_data_t *s, float prev_speed_kmh, float dt_s);
void event_publish(const char *type, int severity, const char *msg, bool force);

// ---------------- net.c
void net_start(void);
bool net_mqtt_connected(void);
void net_pub(const char *suffix, const char *json, int qos, bool retain);
void net_publish_telemetry(void);
void net_publish_status(void);
void net_publish_config(void);
int8_t net_rssi(void);

// ---------------- power.c
void power_init(void);
void power_update(const sensor_data_t *s);
uint32_t power_sample_period_ms(void);
uint32_t power_telemetry_period_s(void);
void power_request_sleep(void);
const char *power_wake_reason(void);
void power_ai_boost(bool on);

// ---------------- ai_cmd.cpp
void ai_init(void);
// runs YOLO on /spiffs/img/<file>; fills json_out with ai/result payload. returns command string
const char *ai_infer_file(const char *file, const char *req_id, char *json_out, size_t len);
bool ai_execute(const char *command);

double now_ts(void);

#ifdef __cplusplus
}
#endif
