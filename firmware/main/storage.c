// Flash storage: NVS (configuration, Wi-Fi credentials) + SPIFFS (timestamped history, command images)
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_spiffs.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "sentinel.h"

static const char *TAG = "storage";
#define HIST_PATH "/spiffs/hist.csv"
#define HIST_OLD  "/spiffs/hist.old"
#define NVS_NS    "sentinel"

app_config_t g_cfg;
static int s_hist_rows = -1;

void cfg_defaults(app_config_t *c) {
    memset(c, 0, sizeof(*c));
    c->telemetry_s = 2; c->idle_telemetry_s = 30; c->park_wake_s = 300;
    c->crash_g = 3.0f; c->brake_g = 0.45f; c->co_ppm_max = 35; c->heat_c = 35; c->park_cm = 40;
    c->auto_lights_lux = 80; c->ai_min_score = 0.5f; c->deep_sleep_enabled = true;
    strlcpy(c->wifi_ssid, CONFIG_SD_WIFI_SSID, sizeof(c->wifi_ssid));
    strlcpy(c->wifi_pass, CONFIG_SD_WIFI_PASS, sizeof(c->wifi_pass));
    strlcpy(c->mqtt_uri, CONFIG_SD_MQTT_URI, sizeof(c->mqtt_uri));
}

void storage_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    esp_vfs_spiffs_conf_t conf = {.base_path = "/spiffs", .partition_label = "storage",
                                  .max_files = 6, .format_if_mount_failed = true};
    err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) { ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(err)); return; }
    size_t total = 0, used = 0;
    esp_spiffs_info("storage", &total, &used);
    ESP_LOGI(TAG, "SPIFFS %u/%u kB used", (unsigned)(used / 1024), (unsigned)(total / 1024));
    cfg_load();
}

// Config is stored as one versioned blob: atomic update, single nvs_commit (fewer flash writes).
#define CFG_VERSION 1
typedef struct { uint32_t version; app_config_t cfg; } cfg_blob_t;

void cfg_load(void) {
    cfg_defaults(&g_cfg);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) { ESP_LOGW(TAG, "no config in NVS, defaults"); return; }
    cfg_blob_t blob; size_t len = sizeof(blob);
    if (nvs_get_blob(h, "cfg", &blob, &len) == ESP_OK && len == sizeof(blob) && blob.version == CFG_VERSION) {
        g_cfg = blob.cfg;
        ESP_LOGI(TAG, "config loaded from NVS (ssid=%s broker=%s)", g_cfg.wifi_ssid, g_cfg.mqtt_uri);
    }
    nvs_close(h);
}

bool cfg_save(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    cfg_blob_t blob = {.version = CFG_VERSION, .cfg = g_cfg};
    esp_err_t e = nvs_set_blob(h, "cfg", &blob, sizeof(blob));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "config saved: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

static int count_rows(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    int n = 0, c; while ((c = fgetc(f)) != EOF) if (c == '\n') n++;
    fclose(f); return n;
}

// History = CSV ring of two files (hist.csv + hist.old) → bounded flash usage, wear spread by SPIFFS.
bool hist_append(const sensor_data_t *s, power_mode_t m) {
    if (s_hist_rows < 0) s_hist_rows = count_rows(HIST_PATH);
    if (s_hist_rows >= CONFIG_SD_HIST_MAX_ROWS) {
        remove(HIST_OLD); rename(HIST_PATH, HIST_OLD); s_hist_rows = 0;
    }
    FILE *f = fopen(HIST_PATH, "a"); if (!f) return false;
    fprintf(f, "%lld,%.2f,%.1f,%.1f,%.3f,%d,%d,%.6f,%.6f,%.1f,%d,%.2f,%s\n",
            (long long)s->ts, s->temp, s->hum, s->co_ppm, s->g, (int)s->dist_cm, (int)s->lux,
            s->lat, s->lon, s->speed_kmh, s->occupancy, s->batt_v, POWER_MODE_STR[m]);
    fclose(f);
    s_hist_rows++;
    return true;
}

int hist_query(double from, double to, int limit, hist_cb_t cb, void *ctx) {
    // count matching rows first so we can return the *latest* `limit` rows
    const char *files[2] = {HIST_OLD, HIST_PATH};
    char line[160]; int match = 0, sent = 0;
    for (int pass = 0; pass < 2; pass++) {
        int idx = 0;
        for (int i = 0; i < 2; i++) {
            FILE *f = fopen(files[i], "r"); if (!f) continue;
            while (fgets(line, sizeof(line), f)) {
                double ts = atof(line);
                if (ts < from || ts > to) continue;
                if (pass == 0) { match++; continue; }
                if (idx++ < match - limit) continue;
                line[strcspn(line, "\r\n")] = 0;
                sent++;
                if (!cb(line, ctx)) { fclose(f); return sent; }
            }
            fclose(f);
        }
    }
    return sent;
}

int img_list(char names[][48], int max) {
    DIR *d = opendir("/spiffs"); if (!d) return 0;
    struct dirent *e; int n = 0;
    while ((e = readdir(d)) && n < max) {        // SPIFFS is flat: "img/stop.jpg" is a file name
        const char *nm = e->d_name;
        if (strncmp(nm, "img/", 4) == 0) nm += 4;
        size_t l = strlen(nm);
        if (l > 4 && strcasecmp(nm + l - 4, ".jpg") == 0) strlcpy(names[n++], nm, 48);
    }
    closedir(d); return n;
}
