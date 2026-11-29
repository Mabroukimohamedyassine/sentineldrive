#include <ctype.h>
// Connectivity: Wi-Fi STA (modem sleep), SNTP, MQTT client (esp-mqtt) + command dispatcher.
// Topics & payloads: docs/mqtt-contract.md
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "mqtt_client.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sentinel.h"

static const char *TAG = "net";
static esp_mqtt_client_handle_t s_mqtt;
static bool s_connected;
static char s_root[48];
static QueueHandle_t s_work_q;           // heavy requests (history, AI) handled off the MQTT task
typedef struct { char topic[24]; char *data; } work_t;

const char *POWER_MODE_STR[] = {"ACTIVE", "IDLE", "PARKED", "ARMED"};

double now_ts(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec + tv.tv_usec / 1e6; }
bool net_mqtt_connected(void) { return s_connected; }

int8_t net_rssi(void) { wifi_ap_record_t ap; return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0; }

void net_pub(const char *suffix, const char *json, int qos, bool retain) {
    if (!s_mqtt || !s_connected) return;
    char t[96]; snprintf(t, sizeof(t), "%s%s", s_root, suffix);
    esp_mqtt_client_publish(s_mqtt, t, json, 0, qos, retain);
}

void net_publish_status(void) {
    char b[200];
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), &ip);
    snprintf(b, sizeof(b), "{\"online\":true,\"fw\":\"%s\",\"uptime_s\":%lld,\"power_mode\":\"%s\",\"ip\":\"" IPSTR "\",\"rssi\":%d,\"wake\":\"%s\"}",
             FW_VERSION, esp_timer_get_time() / 1000000, POWER_MODE_STR[g_state.mode], IP2STR(&ip.ip), net_rssi(), power_wake_reason());
    net_pub("status", b, 1, true);
}

void net_publish_config(void) {
    const app_config_t *c = &g_cfg;
    char b[768];
    snprintf(b, sizeof(b),
             "{\"telemetry_s\":%u,\"idle_telemetry_s\":%u,\"park_wake_s\":%u,\"crash_g\":%.2f,\"brake_g\":%.2f,"
             "\"co_ppm_max\":%.0f,\"heat_c\":%.1f,\"park_cm\":%.0f,\"auto_lights_lux\":%.0f,\"wifi_ssid\":\"%s\","
             "\"mqtt_uri\":\"%s\",\"ai_min_score\":%.2f,\"deep_sleep_enabled\":%s}",
             c->telemetry_s, c->idle_telemetry_s, c->park_wake_s, c->crash_g, c->brake_g, c->co_ppm_max, c->heat_c,
             c->park_cm, c->auto_lights_lux, c->wifi_ssid, c->mqtt_uri, c->ai_min_score, c->deep_sleep_enabled ? "true" : "false");
    net_pub("config/state", b, 1, true);
}

void net_publish_telemetry(void) {
    const sensor_data_t *s = &g_sens;
    char b[640];
    snprintf(b, sizeof(b),
             "{\"ts\":%.2f,\"temp\":%.2f,\"hum\":%.1f,\"co_ppm\":%.1f,\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,\"g\":%.3f,"
             "\"gyro_dps\":%.1f,\"dist_cm\":%.0f,\"lux\":%.0f,\"pir\":%s,\"occupancy\":%s,\"lat\":%.6f,\"lon\":%.6f,"
             "\"speed_kmh\":%.1f,\"heading\":%.0f,\"batt_v\":%.2f,\"power_mode\":\"%s\",\"armed\":%s,\"engine\":%s,"
             "\"fan\":%s,\"lights\":%s,\"buzzer\":%s,\"led\":\"%s\",\"gps_fix\":%s,\"rssi\":%d,\"heap\":%u}",
             s->ts, s->temp, s->hum, s->co_ppm, s->ax, s->ay, s->az, s->g, s->gyro_dps, s->dist_cm, s->lux,
             s->pir ? "true" : "false", s->occupancy ? "true" : "false", s->lat, s->lon, s->speed_kmh, s->heading,
             s->batt_v, POWER_MODE_STR[g_state.mode], g_state.armed ? "true" : "false", s->engine ? "true" : "false",
             g_state.fan ? "true" : "false", g_state.lights ? "true" : "false", g_state.buzzer ? "true" : "false",
             g_state.led, s->gps_fix ? "true" : "false", net_rssi(), (unsigned)esp_get_free_heap_size());
    net_pub("telemetry", b, 0, false);
}

// req_id comes from the network: build JSON with cJSON so quotes/backslashes are escaped (no JSON injection)
static void ack(const char *req_id, bool ok, const char *msg) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "req_id", req_id ? req_id : "");
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "msg", msg ? msg : "");
    char *s = cJSON_PrintUnformatted(o);
    if (s) { net_pub("ack", s, 1, false); free(s); }
    cJSON_Delete(o);
}

// identifiers echoed inside hand-built JSON (file names, req_id for ai/result) must be [A-Za-z0-9._-]
static bool safe_ident(const char *s, size_t max) {
    if (!s || !*s || strlen(s) > max) return false;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_' && *s != '-') return false;
    return true;
}

// ------------------------------------------------------------ handlers
static void handle_cmd(cJSON *j) {
    const char *rid = cJSON_GetStringValue(cJSON_GetObjectItem(j, "req_id"));
    const char *a = cJSON_GetStringValue(cJSON_GetObjectItem(j, "action"));
    cJSON *v = cJSON_GetObjectItem(j, "value");
    if (!a) { ack(rid, false, "missing action"); return; }
    bool on = v && (cJSON_IsTrue(v) || (cJSON_IsNumber(v) && v->valuedouble > 0));
    if (!strcmp(a, "buzzer")) act_buzzer(on, cJSON_IsNumber(v) && v->valuedouble > 1 ? (uint32_t)v->valuedouble : 0);
    else if (!strcmp(a, "led")) act_led(cJSON_IsString(v) ? v->valuestring : "off");
    else if (!strcmp(a, "fan")) act_fan(on);
    else if (!strcmp(a, "lights")) act_lights(on);
    else if (!strcmp(a, "arm")) { g_state.armed = true; g_state.mode = PM_ARMED; }
    else if (!strcmp(a, "disarm")) { g_state.armed = false; act_buzzer(false, 0); }
    else if (!strcmp(a, "locate")) act_locate();
    else if (!strcmp(a, "snapshot")) net_publish_telemetry();
    else if (!strcmp(a, "sleep")) { ack(rid, true, "entering deep sleep"); power_request_sleep(); return; }
    else if (!strcmp(a, "reboot")) { ack(rid, true, "rebooting"); vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); }
    else { ack(rid, false, "unknown action"); return; }
    ack(rid, true, a);
}

#define CFG_NUM(key, field, lo, hi) do { cJSON *x = cJSON_GetObjectItem(j, key); \
    if (cJSON_IsNumber(x)) { if (x->valuedouble < lo || x->valuedouble > hi) bad++; else c->field = x->valuedouble; } } while (0)
#define CFG_STR(key, field) do { cJSON *x = cJSON_GetObjectItem(j, key); \
    if (cJSON_IsString(x)) { strlcpy(c->field, x->valuestring, sizeof(c->field)); net_changed = true; } } while (0)

static void handle_config_set(cJSON *j) {
    app_config_t *c = &g_cfg; int bad = 0; bool net_changed = false;
    CFG_NUM("telemetry_s", telemetry_s, 1, 3600);   CFG_NUM("idle_telemetry_s", idle_telemetry_s, 5, 3600);
    CFG_NUM("park_wake_s", park_wake_s, 30, 86400); CFG_NUM("crash_g", crash_g, 1.5, 16);
    CFG_NUM("brake_g", brake_g, 0.2, 2);            CFG_NUM("co_ppm_max", co_ppm_max, 5, 1000);
    CFG_NUM("heat_c", heat_c, 20, 60);              CFG_NUM("park_cm", park_cm, 5, 300);
    CFG_NUM("auto_lights_lux", auto_lights_lux, 0, 2000); CFG_NUM("ai_min_score", ai_min_score, 0.05, 0.99);
    cJSON *ds = cJSON_GetObjectItem(j, "deep_sleep_enabled"); if (cJSON_IsBool(ds)) c->deep_sleep_enabled = cJSON_IsTrue(ds);
    CFG_STR("wifi_ssid", wifi_ssid); CFG_STR("wifi_pass", wifi_pass); CFG_STR("mqtt_uri", mqtt_uri);
    bool ok = cfg_save();
    net_publish_config();
    ack(cJSON_GetStringValue(cJSON_GetObjectItem(j, "req_id")), ok && !bad,
        bad ? "some values out of range" : net_changed ? "saved to NVS, reboot to apply network" : "saved to NVS");
}

typedef struct { cJSON *rows; int n, chunk; const char *rid; } hist_ctx_t;
static void hist_flush(hist_ctx_t *h, bool last) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "req_id", h->rid ? h->rid : "");
    cJSON_AddNumberToObject(o, "chunk", h->chunk++);
    cJSON_AddBoolToObject(o, "last", last);
    cJSON_AddItemToObject(o, "cols", cJSON_CreateRaw("[\"ts\",\"temp\",\"hum\",\"co_ppm\",\"g\",\"dist_cm\",\"lux\",\"lat\",\"lon\",\"speed_kmh\",\"occupancy\",\"batt_v\",\"power_mode\"]"));
    cJSON_AddItemToObject(o, "rows", h->rows);
    char *s = cJSON_PrintUnformatted(o);
    net_pub("history/data", s, 1, false);
    free(s); cJSON_Delete(o);
    h->rows = cJSON_CreateArray(); h->n = 0;
}
static bool hist_row_cb(const char *row, void *ctx) {
    hist_ctx_t *h = ctx;
    // CSV row → JSON array: numbers stay numbers, last column (mode) quoted
    char buf[200]; const char *lastc = strrchr(row, ',');
    if (!lastc) return true;                                      // corrupt line (power loss mid-write): skip
    snprintf(buf, sizeof(buf), "[%.*s,\"%s\"]", (int)(lastc - row), row, lastc + 1);
    cJSON_AddItemToArray(h->rows, cJSON_CreateRaw(buf));
    if (++h->n >= 100) hist_flush(h, false);
    return true;
}
static void handle_history(cJSON *j) {
    cJSON *f = cJSON_GetObjectItem(j, "from"), *t = cJSON_GetObjectItem(j, "to"), *l = cJSON_GetObjectItem(j, "limit");
    hist_ctx_t h = {.rows = cJSON_CreateArray(), .rid = cJSON_GetStringValue(cJSON_GetObjectItem(j, "req_id"))};
    hist_query(cJSON_IsNumber(f) ? f->valuedouble : 0, cJSON_IsNumber(t) ? t->valuedouble : 4e9,
               cJSON_IsNumber(l) ? (l->valueint < 1 ? 1 : l->valueint > 5000 ? 5000 : l->valueint) : 500, hist_row_cb, &h);
    hist_flush(&h, true);
    cJSON_Delete(h.rows);
}

static void handle_ai_list(void) {
    static char names[24][48]; int n = img_list(names, 24);
    cJSON *o = cJSON_CreateObject(), *a = cJSON_AddArrayToObject(o, "files");
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(a, cJSON_CreateString(names[i]));
    char *s = cJSON_PrintUnformatted(o); net_pub("ai/files", s, 1, false); free(s); cJSON_Delete(o);
}

static void handle_ai(cJSON *j) {
    const char *file = cJSON_GetStringValue(cJSON_GetObjectItem(j, "file"));
    const char *rid = cJSON_GetStringValue(cJSON_GetObjectItem(j, "req_id"));
    if (!safe_ident(file, 40) || strstr(file, "..")) { ack(rid, false, "bad file name"); return; }
    if (rid && !safe_ident(rid, 32)) rid = NULL;
    char *out = heap_caps_malloc(1024, MALLOC_CAP_DEFAULT);
    if (!out) { ack(rid, false, "out of memory"); return; }
    const char *cmd = ai_infer_file(file, rid, out, 1024);
    net_pub("ai/result", out, 1, false);
    char m[96]; snprintf(m, sizeof(m), "%s -> %s", file, cmd);
    event_publish("AI_COMMAND", 1, m, true);
    free(out);
}

// worker task: long jobs (flash scans, YOLO inference) never block the MQTT event loop
static void work_task(void *arg) {
    work_t w;
    for (;;) {
        if (xQueueReceive(s_work_q, &w, portMAX_DELAY) != pdTRUE) continue;
        cJSON *j = cJSON_Parse(w.data);
        if (j) {
            if (!strcmp(w.topic, "history/get")) handle_history(j);
            else if (!strcmp(w.topic, "ai/infer")) handle_ai(j);
            else if (!strcmp(w.topic, "ai/list")) handle_ai_list();
            cJSON_Delete(j);
        }
        free(w.data);
    }
}

static void on_message(const char *topic, int tlen, const char *data, int dlen) {
    int rl = strlen(s_root);
    if (tlen <= rl) return;
    char sfx[24]; int sl = tlen - rl; if (sl >= (int)sizeof(sfx)) return;
    memcpy(sfx, topic + rl, sl); sfx[sl] = 0;
    if (!strcmp(sfx, "history/get") || !strcmp(sfx, "ai/infer") || !strcmp(sfx, "ai/list")) {
        work_t w; strlcpy(w.topic, sfx, sizeof(w.topic));
        w.data = strndup(data, dlen);
        if (xQueueSend(s_work_q, &w, 0) != pdTRUE) free(w.data);
        return;
    }
    cJSON *j = cJSON_ParseWithLength(data, dlen);
    if (!j) return;
    if (!strcmp(sfx, "cmd")) handle_cmd(j);
    else if (!strcmp(sfx, "config/set")) handle_config_set(j);
    else if (!strcmp(sfx, "config/get")) net_publish_config();
    cJSON_Delete(j);
}

static void mqtt_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED: {
        s_connected = true;
        const char *subs[] = {"cmd", "config/set", "config/get", "history/get", "ai/infer", "ai/list"};
        char t[80];
        for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
            snprintf(t, sizeof(t), "%s%s", s_root, subs[i]); esp_mqtt_client_subscribe(s_mqtt, t, 1);
        }
        net_publish_status(); net_publish_config();
        ESP_LOGI(TAG, "MQTT connected");
        break;
    }
    case MQTT_EVENT_DISCONNECTED: s_connected = false; ESP_LOGW(TAG, "MQTT disconnected"); break;
    case MQTT_EVENT_DATA: on_message(e->topic, e->topic_len, e->data, e->data_len); break;
    default: break;
    }
}

static void wifi_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { vTaskDelay(pdMS_TO_TICKS(2000)); esp_wifi_connect(); }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "Wi-Fi up");
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        static bool sntp_started; if (!sntp_started) { esp_netif_sntp_init(&sc); sntp_started = true; }
        esp_mqtt_client_start(s_mqtt);
    }
}

void net_start(void) {
    snprintf(s_root, sizeof(s_root), "sentinel/%s/", CONFIG_SD_DEVICE_ID);
    s_work_q = xQueueCreate(4, sizeof(work_t));
    xTaskCreatePinnedToCore(work_task, "net_work", 12288, NULL, 4, NULL, 1);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wc));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_handler, NULL);
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, g_cfg.wifi_ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, g_cfg.wifi_pass, sizeof(cfg.sta.password));
    cfg.sta.listen_interval = 3;                       // wake for every 3rd DTIM beacon (modem sleep)
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &cfg);

    // MQTT: LWT marks the device offline if it disappears; keepalive sized for modem sleep
    static char lwt_topic[64];
    snprintf(lwt_topic, sizeof(lwt_topic), "%sstatus", s_root);
    esp_mqtt_client_config_t mc = {
        .broker.address.uri = g_cfg.mqtt_uri,
        .session.last_will = {.topic = lwt_topic, .msg = "{\"online\":false}", .qos = 1, .retain = 1},
        .session.keepalive = 60,
        .credentials.client_id = CONFIG_SD_DEVICE_ID,
        .buffer.size = 4096,
    };
    s_mqtt = esp_mqtt_client_init(&mc);
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_handler, NULL);
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);                // radio sleeps between beacons: ~20 mA avg vs ~100 mA
}
