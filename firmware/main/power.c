// Energy optimisation (see report §Optimisation):
//  1. DFS: CPU 240 MHz only when busy, 40 MHz otherwise (esp_pm).
//  2. Automatic light sleep in FreeRTOS idle (tickless idle) — Wi-Fi stays associated (modem sleep, DTIM×3).
//  3. Deep sleep when parked & nobody inside (≈ 10–20 µA SoC + sensors in standby):
//       wake sources = ext1 (PIR | MPU6050 motion INT | ignition ACC) + RTC timer (park_wake_s) for periodic checks.
//  4. Adaptive sampling/telemetry periods per mode; sensors put in low-power modes before sleep.
#include <string.h>
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "driver/rtc_io.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sentinel.h"

static const char *TAG = "power";
RTC_DATA_ATTR static uint32_t s_boot_count;     // survives deep sleep (RTC slow memory)
RTC_DATA_ATTR static bool s_rtc_armed;
static const char *s_wake = "power-on";
static int64_t s_parked_since;
static esp_pm_lock_handle_t s_cpu_lock;

void power_init(void) {
    s_boot_count++;
    switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_TIMER: s_wake = "timer"; break;
    case ESP_SLEEP_WAKEUP_EXT1: {
        uint64_t m = esp_sleep_get_ext1_wakeup_status();
        s_wake = m & (1ULL << PIN_IGNITION) ? "ignition" : m & (1ULL << PIN_PIR) ? "pir" : "motion";
        break;
    }
    default: break;
    }
    g_state.armed = s_rtc_armed;
    ESP_LOGI(TAG, "boot #%lu, wake=%s, armed=%d", (unsigned long)s_boot_count, s_wake, g_state.armed);
    for (int p = 0; p < 3; p++) {                 // release pins held during deep sleep
        gpio_num_t pins[3] = {PIN_PIR, PIN_MPU_INT, PIN_IGNITION};
        if (rtc_gpio_is_valid_gpio(pins[p])) rtc_gpio_deinit(pins[p]);
    }
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm = {.max_freq_mhz = 240, .min_freq_mhz = 40, .light_sleep_enable = true};
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ai", &s_cpu_lock);
#endif
}

const char *power_wake_reason(void) { return s_wake; }

uint32_t power_sample_period_ms(void) { return g_state.mode == PM_ACTIVE ? 100 : 1000; }
uint32_t power_telemetry_period_s(void) {
    return g_state.mode == PM_ACTIVE ? g_cfg.telemetry_s : g_cfg.idle_telemetry_s;
}

static void enter_deep_sleep(void) {
    ESP_LOGW(TAG, "deep sleep for %us (or motion/PIR/ignition)", g_cfg.park_wake_s);
    s_rtc_armed = g_state.armed;
    net_publish_status();
    vTaskDelay(pdMS_TO_TICKS(300));                 // let MQTT flush
    esp_wifi_stop();
    act_led("off"); act_buzzer(false, 0); act_fan(false); act_lights(false);
    mpu_enable_motion_wakeup(g_state.armed ? 0.06f : 0.15f);   // armed = more sensitive
    uint64_t mask = (1ULL << PIN_PIR) | (1ULL << PIN_MPU_INT) | (1ULL << PIN_IGNITION);
    esp_sleep_enable_ext1_wakeup(mask, ESP_EXT1_WAKEUP_ANY_HIGH);
    rtc_gpio_pulldown_en(PIN_PIR); rtc_gpio_pulldown_en(PIN_MPU_INT); rtc_gpio_pulldown_en(PIN_IGNITION);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);   // keep RTC IO for ext1
    esp_sleep_enable_timer_wakeup((uint64_t)g_cfg.park_wake_s * 1000000ULL);
    esp_deep_sleep_start();
}

void power_request_sleep(void) { enter_deep_sleep(); }

void power_update(const sensor_data_t *s) {
    power_mode_t m;
    if (s->engine) m = PM_ACTIVE;
    else if (g_state.armed) m = PM_ARMED;
    else m = s->occupancy ? PM_IDLE : PM_PARKED;
    if (m != g_state.mode) {
        ESP_LOGI(TAG, "mode %s -> %s", POWER_MODE_STR[g_state.mode], POWER_MODE_STR[m]);
        g_state.mode = m;
        net_publish_status();
        // Wi-Fi: max modem sleep when not driving
        esp_wifi_set_ps(m == PM_ACTIVE ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM);
    }
    int64_t t = esp_timer_get_time();
    bool sleepy = (m == PM_PARKED || m == PM_ARMED) && g_cfg.deep_sleep_enabled;
    if (!sleepy) { s_parked_since = 0; return; }
    if (!s_parked_since) s_parked_since = t;
    // stay awake 20 s after a timer wake (check + receive commands), 120 s after any other transition
    int64_t grace = strcmp(s_wake, "timer") == 0 ? 20000000 : 120000000;
    if (t - s_parked_since > grace) enter_deep_sleep();
}

void power_ai_boost(bool on) {
#if CONFIG_PM_ENABLE
    if (on) esp_pm_lock_acquire(s_cpu_lock); else esp_pm_lock_release(s_cpu_lock);
#endif
}
