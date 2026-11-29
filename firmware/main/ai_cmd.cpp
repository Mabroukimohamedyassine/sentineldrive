// On-device AI: YOLO11n (COCO, int8, ESP-DL) — "detect a command from an image stored in flash".
//   MQTT ai/infer {"file":"stop.jpg"} → read /spiffs/img/stop.jpg → JPEG decode (RGB888, PSRAM)
//   → COCODetect::run() → class→command map (same as vision/command_ai.py) → execute → ai/result.
// Requirements: ESP32-S3 (vector/AI instructions), 8 MB PSRAM (activations), model ≈ 2.8 MB in flash rodata.
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sentinel.h"

#if CONFIG_SD_ENABLE_AI && __has_include("coco_detect.hpp")
#define SD_HAVE_AI 1
#include "coco_detect.hpp"
#include "dl_image_jpeg.hpp"
#else
#define SD_HAVE_AI 0
#endif

static const char *TAG = "ai";

static const char *COCO[80] = {
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck", "boat", "traffic light",
    "fire hydrant", "stop sign", "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
    "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard", "tennis racket", "bottle",
    "wine glass", "cup", "fork", "knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
    "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "couch", "potted plant", "bed",
    "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard", "cell phone", "microwave", "oven",
    "toaster", "sink", "refrigerator", "book", "clock", "vase", "scissors", "teddy bear", "hair drier", "toothbrush"};

// Keep identical to vision/command_ai.py COMMAND_MAP / PRIORITY
struct map_t { const char *cls; const char *cmd; };
static const map_t COMMAND_MAP[] = {
    {"stop sign", "STOP"}, {"person", "PEDESTRIAN_ALERT"}, {"dog", "PET_IN_CAR"}, {"cat", "PET_IN_CAR"},
    {"cell phone", "PHONE_WARNING"}, {"car", "VEHICLE_AHEAD"}, {"truck", "VEHICLE_AHEAD"}, {"bus", "VEHICLE_AHEAD"},
    {"motorcycle", "VEHICLE_AHEAD"}, {"traffic light", "SLOW"}, {"bottle", "DRINK_WARNING"}, {"wine glass", "DRINK_WARNING"}};
static const char *PRIORITY[] = {"STOP", "PEDESTRIAN_ALERT", "PET_IN_CAR", "PHONE_WARNING", "VEHICLE_AHEAD", "SLOW", "DRINK_WARNING"};

static const char *cmd_for(const char *cls) {
    for (auto &m : COMMAND_MAP) if (!strcmp(m.cls, cls)) return m.cmd;
    return nullptr;
}
static int prio(const char *cmd) {
    for (int i = 0; i < 7; i++) if (!strcmp(PRIORITY[i], cmd)) return i;
    return 99;
}

bool ai_execute(const char *c) {
    if (!strcmp(c, "STOP") || !strcmp(c, "PEDESTRIAN_ALERT")) { act_buzzer(true, 1500); act_led("red"); }
    else if (!strcmp(c, "SLOW") || !strcmp(c, "VEHICLE_AHEAD")) act_led("yellow");
    else if (!strcmp(c, "PHONE_WARNING")) act_led("blue");
    else if (!strcmp(c, "PET_IN_CAR")) { act_fan(true); act_led("blue"); }
    else if (!strcmp(c, "DRINK_WARNING")) act_led("red");
    else if (!strcmp(c, "NONE")) act_led("green");
    else return false;
    return true;
}

#if SD_HAVE_AI
static COCODetect *s_det = nullptr;
#endif

void ai_init(void) {
#if SD_HAVE_AI
    ESP_LOGI(TAG, "YOLO11n enabled (model loaded lazily on first request), PSRAM free %u kB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
#else
    ESP_LOGW(TAG, "AI disabled in this build (needs ESP32-S3 + coco_detect component)");
#endif
}

const char *ai_infer_file(const char *file, const char *req_id, char *out, size_t len) {
    const char *best = "NONE";
    int64_t t0 = esp_timer_get_time();
    char path[80];
    snprintf(path, sizeof(path), "/spiffs/img/%s", file);
#if SD_HAVE_AI
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(out, len, "{\"req_id\":\"%s\",\"file\":\"%s\",\"detections\":[],\"command\":\"NONE\",\"executed\":false,\"error\":\"file not found\"}", req_id ? req_id : "", file); return "NONE"; }
    struct stat st;
    uint8_t *jpg = nullptr;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 512 * 1024 ||
        !(jpg = (uint8_t *)heap_caps_malloc(st.st_size, MALLOC_CAP_SPIRAM)) || fread(jpg, 1, st.st_size, f) != (size_t)st.st_size) {
        fclose(f); heap_caps_free(jpg);
        snprintf(out, len, "{\"req_id\":\"%s\",\"file\":\"%s\",\"detections\":[],\"command\":\"NONE\",\"executed\":false,\"error\":\"cannot read image\"}", req_id ? req_id : "", file);
        return "NONE";
    }
    fclose(f);

    power_ai_boost(true);                                   // lock CPU at 240 MHz during inference
    dl::image::jpeg_img_t jpeg = {.data = jpg, .data_len = (size_t)st.st_size};
    dl::image::img_t img = dl::image::sw_decode_jpeg(jpeg, dl::image::DL_IMAGE_PIX_TYPE_RGB888);
    heap_caps_free(jpg);
    if (!img.data) {
        power_ai_boost(false);
        snprintf(out, len, "{\"req_id\":\"%s\",\"file\":\"%s\",\"detections\":[],\"command\":\"NONE\",\"executed\":false,\"error\":\"JPEG decode failed\"}", req_id ? req_id : "", file);
        return "NONE";
    }
    if (!s_det) s_det = new COCODetect();                   // loads int8 YOLO11n from flash once
    auto &results = s_det->run(img);
    power_ai_boost(false);

    int n = snprintf(out, len, "{\"req_id\":\"%s\",\"file\":\"%s\",\"detections\":[", req_id ? req_id : "", file);
    float best_score = 0; int best_p = 99, k = 0;
    for (const auto &r : results) {
        if (r.score < g_cfg.ai_min_score) continue;
        const char *cls = (r.category >= 0 && r.category < 80) ? COCO[r.category] : "?";
        if (n < (int)len - 120)
            n += snprintf(out + n, len - n, "%s{\"cls\":\"%s\",\"score\":%.3f,\"box\":[%d,%d,%d,%d]}", k++ ? "," : "",
                          cls, r.score, r.box[0], r.box[1], r.box[2] - r.box[0], r.box[3] - r.box[1]);
        const char *c = cmd_for(cls);
        if (c && (prio(c) < best_p || (prio(c) == best_p && r.score > best_score))) { best = c; best_p = prio(c); best_score = r.score; }
    }
    heap_caps_free(img.data);
#else
    int n = snprintf(out, len, "{\"req_id\":\"%s\",\"file\":\"%s\",\"error\":\"AI not built\",\"detections\":[", req_id ? req_id : "", file);
#endif
    bool ex = ai_execute(best);
    snprintf(out + n, len - n, "],\"command\":\"%s\",\"executed\":%s,\"latency_ms\":%lld}", best, ex ? "true" : "false",
             (esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "%s -> %s", file, best);
    return best;
}
