// Event detection: thresholds from g_cfg (editable over MQTT), 10 s debounce per type,
// local protective reaction + MQTT event (QoS 1).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "sentinel.h"

static const char *TAG = "events";
typedef struct { const char *type; int64_t last; } deb_t;
static deb_t s_deb[] = {{"CRASH", 0}, {"HARSH_BRAKE", 0}, {"CO_ALERT", 0}, {"HEATSTROKE_RISK", 0}, {"THEFT", 0},
                        {"PARK_PROXIMITY", 0}, {"LOW_BATTERY", 0}, {"AI_COMMAND", 0}};

void event_publish(const char *type, int severity, const char *msg, bool force) {
    int64_t t = esp_timer_get_time();
    for (size_t i = 0; i < sizeof(s_deb) / sizeof(s_deb[0]); i++) {
        if (!strcmp(s_deb[i].type, type)) {
            if (!force && s_deb[i].last && t - s_deb[i].last < 10000000) return;
            s_deb[i].last = t;
        }
    }
    char buf[320];
    snprintf(buf, sizeof(buf),
             "{\"ts\":%.0f,\"type\":\"%s\",\"severity\":%d,\"msg\":\"%s\",\"data\":{\"lat\":%.6f,\"lon\":%.6f,\"g\":%.2f,"
             "\"temp\":%.1f,\"co_ppm\":%.1f},\"source\":\"device\"}",
             now_ts(), type, severity, msg, g_sens.lat, g_sens.lon, g_sens.g, g_sens.temp, g_sens.co_ppm);
    ESP_LOGW(TAG, "%s: %s", type, msg);
    net_pub("event", buf, 1, false);
}

void events_check(const sensor_data_t *s, float prev_speed_kmh, float dt_s) {
    const app_config_t *c = &g_cfg;
    char m[96];
    if (s->g > c->crash_g) {
        snprintf(m, sizeof(m), "impact %.1f g", s->g);
        event_publish("CRASH", 3, m, false); act_buzzer(true, 3000); act_led("red");
    }
    // longitudinal decel from GPS speed derivative (IMU axis depends on mounting)
    if (dt_s > 0.2f) {
        float decel_g = (prev_speed_kmh - s->speed_kmh) / 3.6f / dt_s / 9.81f;
        if (decel_g > c->brake_g) { snprintf(m, sizeof(m), "decel %.2f g", decel_g); event_publish("HARSH_BRAKE", 1, m, false); }
    }
    if (s->co_ppm > c->co_ppm_max) {
        snprintf(m, sizeof(m), "CO %.0f ppm", s->co_ppm);
        event_publish("CO_ALERT", 3, m, false); act_fan(true); act_buzzer(true, 2000);
    }
    if (!s->engine && s->occupancy && s->temp > c->heat_c) {
        snprintf(m, sizeof(m), "occupant in parked car at %.1f C", s->temp);
        event_publish("HEATSTROKE_RISK", 3, m, false); act_fan(true); act_buzzer(true, 2000); act_led("red");
    }
    if (g_state.armed && (s->pir || fabsf(s->g - 1.0f) > 0.15f)) {
        event_publish("THEFT", 2, "intrusion while armed", false); act_buzzer(true, 5000); act_lights(true);
    }
    if (s->engine && s->speed_kmh < 8 && s->dist_cm < c->park_cm) {
        snprintf(m, sizeof(m), "obstacle at %.0f cm", s->dist_cm);
        event_publish("PARK_PROXIMITY", 1, m, false); act_buzzer(true, 150);
    }
    if (s->batt_v > 5 && s->batt_v < 11.6f) {
        snprintf(m, sizeof(m), "battery %.2f V", s->batt_v); event_publish("LOW_BATTERY", 1, m, false);
    }
    // automatic headlights
    if (s->engine) act_lights(s->lux < c->auto_lights_lux);
}
