// SentinelDrive — Smart Vehicle Safety & Telematics Unit (ESP32-S3, ESP-IDF v5.4)
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sentinel.h"

static const char *TAG = "main";

// Acquisition loop: 10 Hz motion (crash detection) while driving, 1 Hz full read; much slower when parked.
static void sensor_task(void *arg) {
    int64_t last_full = 0, last_tx = 0, last_log = 0;
    float prev_speed = 0; int64_t prev_speed_t = esp_timer_get_time();
    for (;;) {
        int64_t t = esp_timer_get_time();
        bool full = t - last_full >= 1000000;
        sensors_read(&g_sens, !full);
        if (g_sens.g > g_cfg.crash_g) events_check(&g_sens, prev_speed, 0);   // instant crash path
        if (full) {
            last_full = t;
            float dt = (t - prev_speed_t) / 1e6f;
            events_check(&g_sens, prev_speed, dt);
            prev_speed = g_sens.speed_kmh; prev_speed_t = t;
            power_update(&g_sens);
        }
        if (t - last_tx >= (int64_t)power_telemetry_period_s() * 1000000) { net_publish_telemetry(); last_tx = t; }
        int64_t log_every = g_state.mode == PM_ACTIVE ? 5000000 : 60000000;
        if (t - last_log >= log_every && g_sens.ts > 1700000000) { hist_append(&g_sens, g_state.mode); last_log = t; }
        vTaskDelay(pdMS_TO_TICKS(power_sample_period_ms()));
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "SentinelDrive fw %s", FW_VERSION);
    storage_init();          // NVS config + SPIFFS
    act_init();
    sensors_init();
    power_init();            // wake reason, DFS + auto light sleep
    act_led("green");
    net_start();             // Wi-Fi + MQTT
    ai_init();
    xTaskCreatePinnedToCore(sensor_task, "sensors", 6144, NULL, 5, NULL, 0);
    // periodic status heartbeat
    for (;;) { vTaskDelay(pdMS_TO_TICKS(30000)); if (net_mqtt_connected()) net_publish_status(); }
}
