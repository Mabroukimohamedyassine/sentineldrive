// Sensor acquisition + processing:
//  MPU6050 (I2C) accel/gyro + motion-interrupt for wake-up, DHT22 (1-wire bit-bang), MQ-7 CO (ADC),
//  LDR (ADC), battery divider (ADC), HC-SR04 (GPIO timing), PIR (GPIO), ignition (GPIO), NEO-6M GPS (UART NMEA)
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "sentinel.h"

static const char *TAG = "sensors";
sensor_data_t g_sens;

// ------------------------------------------------------------------ MPU6050
#define MPU_ADDR 0x68
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_mpu;
static bool s_mpu_ok;

static esp_err_t mpu_w(uint8_t reg, uint8_t val) {
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(s_mpu, b, 2, 50);
}

static void mpu_init(void) {
    i2c_master_bus_config_t bc = {.i2c_port = I2C_NUM_0, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                  .flags.enable_internal_pullup = true};
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &s_bus));
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = MPU_ADDR, .scl_speed_hz = 400000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &dc, &s_mpu));
    s_mpu_ok = mpu_w(0x6B, 0x01) == ESP_OK;        // wake, PLL gyro-X clock
    mpu_w(0x1A, 0x03);                              // DLPF 44 Hz: removes engine vibration
    mpu_w(0x1B, 0x08);                              // gyro ±500 dps
    mpu_w(0x1C, 0x10);                              // accel ±8 g (crash pulses exceed 4 g)
    ESP_LOGI(TAG, "MPU6050 %s", s_mpu_ok ? "ok" : "NOT FOUND");
}

static void mpu_read(sensor_data_t *s) {
    if (!s_mpu_ok) return;
    uint8_t reg = 0x3B, d[14];
    if (i2c_master_transmit_receive(s_mpu, &reg, 1, d, 14, 50) != ESP_OK) return;
    int16_t ax = d[0] << 8 | d[1], ay = d[2] << 8 | d[3], az = d[4] << 8 | d[5];
    int16_t gx = d[8] << 8 | d[9], gy = d[10] << 8 | d[11], gz = d[12] << 8 | d[13];
    s->ax = ax / 4096.0f; s->ay = ay / 4096.0f; s->az = az / 4096.0f;   // ±8 g → 4096 LSB/g
    s->g = sqrtf(s->ax * s->ax + s->ay * s->ay + s->az * s->az);
    s->gyro_dps = sqrtf((float)gx * gx + (float)gy * gy + (float)gz * gz) / 65.5f;
}

// Before deep sleep: MPU in low-power cycle mode, accel-only, motion interrupt on INT pin (active high, latched).
void mpu_enable_motion_wakeup(float threshold_g) {
    if (!s_mpu_ok) return;
    mpu_w(0x1C, 0x01);                                 // ±2 g, DHPF 5 Hz (motion = change, ignores gravity)
    mpu_w(0x1F, (uint8_t)fminf(255, threshold_g / 0.002f)); // MOT_THR, 2 mg/LSB
    mpu_w(0x20, 2);                                    // MOT_DUR 2 ms
    mpu_w(0x37, 0x20);                                 // INT_PIN_CFG: latch until read, active high
    mpu_w(0x38, 0x40);                                 // INT_ENABLE: motion
    mpu_w(0x6C, 0x47);                                 // LP_WAKE 5 Hz + gyro standby
    mpu_w(0x6B, 0x20);                                 // CYCLE mode (~10 µA)
}

// ------------------------------------------------------------------ ADC (MQ-7, LDR, battery)
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali[3];
static const adc_channel_t ADC_CH[3] = {ADC_CHANNEL_0, ADC_CHANNEL_1, ADC_CHANNEL_2}; // GPIO1,2,3 on S3

static void adc_init(void) {
    adc_oneshot_unit_init_cfg_t uc = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&uc, &s_adc));
    adc_oneshot_chan_cfg_t cc = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    for (int i = 0; i < 3; i++) {
        adc_oneshot_config_channel(s_adc, ADC_CH[i], &cc);
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t k = {.unit_id = ADC_UNIT_1, .chan = ADC_CH[i], .atten = ADC_ATTEN_DB_12,
                                             .bitwidth = ADC_BITWIDTH_DEFAULT};
        if (adc_cali_create_scheme_curve_fitting(&k, &s_cali[i]) != ESP_OK) s_cali[i] = NULL;
#endif
    }
}

static float adc_mv(int i) {       // 8-sample average, calibrated
    int sum = 0, raw;
    for (int k = 0; k < 8; k++) { adc_oneshot_read(s_adc, ADC_CH[i], &raw); sum += raw; }
    raw = sum / 8;
    int mv = raw * 3300 / 4095;
    if (s_cali[i]) adc_cali_raw_to_voltage(s_cali[i], raw, &mv);
    return (float)mv;
}

// MQ-7: module RL = 10 kΩ, AOUT divided ×(2/3) to stay < 3.3 V. Rs/R0 → ppm with datasheet curve fit.
#define MQ7_R0_KOHM 10.0f
static float mq7_ppm(float mv) {
    float vout = mv * 1.5f / 1000.0f; if (vout < 0.05f) vout = 0.05f;
    float rs = 10.0f * (5.0f - vout) / vout;
    return 99.042f * powf(rs / MQ7_R0_KOHM, -1.518f);
}
// LDR (GL5528) to GND, 10 kΩ pull-up: R = 10k·V/(3.3−V), lux ≈ (R10 / R)^(1/γ)·10
static float ldr_lux(float mv) {
    float v = mv / 1000.0f; if (v > 3.29f) v = 3.29f; if (v < 0.01f) v = 0.01f;
    float r = 10000.0f * v / (3.3f - v);
    return 10.0f * powf(50000.0f / r, 1.0f / 0.7f);
}

// ------------------------------------------------------------------ DHT22
static bool dht_read(float *t, float *h) {
    uint8_t d[5] = {0};
    gpio_set_direction(PIN_DHT22, GPIO_MODE_OUTPUT_OD);
    gpio_set_level(PIN_DHT22, 0); esp_rom_delay_us(1200);
    gpio_set_level(PIN_DHT22, 1); esp_rom_delay_us(30);
    gpio_set_direction(PIN_DHT22, GPIO_MODE_INPUT);
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    bool ok = true;
    portENTER_CRITICAL(&mux);                       // timing-critical: ~5 ms
    int64_t t0;
    for (int phase = 0; phase < 3 && ok; phase++) { // response: low 80 µs, high 80 µs
        int lvl = phase & 1 ? 0 : 1;
        t0 = esp_timer_get_time();
        while (gpio_get_level(PIN_DHT22) == lvl) if (esp_timer_get_time() - t0 > 100) { ok = false; break; }
    }
    for (int i = 0; i < 40 && ok; i++) {
        t0 = esp_timer_get_time();
        while (gpio_get_level(PIN_DHT22) == 0) if (esp_timer_get_time() - t0 > 80) { ok = false; break; }
        t0 = esp_timer_get_time();
        while (gpio_get_level(PIN_DHT22) == 1) if (esp_timer_get_time() - t0 > 100) { ok = false; break; }
        if (esp_timer_get_time() - t0 > 40) d[i / 8] |= 1 << (7 - i % 8);   // >40 µs high = '1'
    }
    portEXIT_CRITICAL(&mux);
    if (!ok || ((d[0] + d[1] + d[2] + d[3]) & 0xFF) != d[4]) return false;
    *h = ((d[0] << 8) | d[1]) / 10.0f;
    int16_t raw = ((d[2] & 0x7F) << 8) | d[3];
    *t = (d[2] & 0x80 ? -raw : raw) / 10.0f;
    return true;
}

// ------------------------------------------------------------------ HC-SR04
static float ultrasonic_cm(void) {
    gpio_set_level(PIN_US_TRIG, 1); esp_rom_delay_us(10); gpio_set_level(PIN_US_TRIG, 0);
    int64_t t0 = esp_timer_get_time();
    while (!gpio_get_level(PIN_US_ECHO)) if (esp_timer_get_time() - t0 > 30000) return 400;
    int64_t t1 = esp_timer_get_time();
    while (gpio_get_level(PIN_US_ECHO)) if (esp_timer_get_time() - t1 > 25000) return 400;
    return (esp_timer_get_time() - t1) / 58.0f;   // µs / 58 = cm
}

// ------------------------------------------------------------------ GPS (NEO-6M, NMEA RMC)
#define GPS_UART UART_NUM_1
static double nmea_deg(const char *v, char hemi) {
    double raw = atof(v); int deg = (int)(raw / 100); double d = deg + (raw - deg * 100) / 60.0;
    return (hemi == 'S' || hemi == 'W') ? -d : d;
}
static void gps_parse_rmc(char *line, sensor_data_t *s) {
    // $GPRMC,hhmmss.ss,A,llll.ll,a,yyyyy.yy,a,x.x,x.x,ddmmyy,...
    char *f[13] = {0}; int n = 0;
    for (char *p = line; n < 13 && p; n++) { f[n] = p; p = strchr(p, ','); if (p) *p++ = 0; }
    if (n < 10 || f[2][0] != 'A') { s->gps_fix = false; return; }
    s->gps_fix = true;
    s->lat = nmea_deg(f[3], f[4][0]); s->lon = nmea_deg(f[5], f[6][0]);
    s->speed_kmh = atof(f[7]) * 1.852f; s->heading = atof(f[8]);
    struct timeval tv; gettimeofday(&tv, NULL);
    if (tv.tv_sec < 1700000000 && strlen(f[9]) == 6) {     // no SNTP yet → set clock from GPS (UTC)
        struct tm tm = {0};
        tm.tm_mday = (f[9][0] - '0') * 10 + f[9][1] - '0'; tm.tm_mon = (f[9][2] - '0') * 10 + f[9][3] - '0' - 1;
        tm.tm_year = 100 + (f[9][4] - '0') * 10 + f[9][5] - '0';
        tm.tm_hour = (f[1][0] - '0') * 10 + f[1][1] - '0'; tm.tm_min = (f[1][2] - '0') * 10 + f[1][3] - '0';
        tm.tm_sec = (f[1][4] - '0') * 10 + f[1][5] - '0';
        tv.tv_sec = mktime(&tm); tv.tv_usec = 0; settimeofday(&tv, NULL);
    }
}
static void gps_poll(sensor_data_t *s) {
    static char line[128]; static int len = 0;
    uint8_t buf[256];
    int n = uart_read_bytes(GPS_UART, buf, sizeof(buf), 0);
    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n') {
            line[len] = 0;
            if (len > 6 && (strncmp(line, "$GPRMC", 6) == 0 || strncmp(line, "$GNRMC", 6) == 0)) gps_parse_rmc(line, s);
            len = 0;
        } else if (c != '\r' && len < (int)sizeof(line) - 1) line[len++] = c;
    }
}

// ------------------------------------------------------------------ public
void sensors_init(void) {
    mpu_init();
    adc_init();
    gpio_config_t in = {.pin_bit_mask = (1ULL << PIN_PIR) | (1ULL << PIN_IGNITION) | (1ULL << PIN_US_ECHO) | (1ULL << PIN_MPU_INT),
                        .mode = GPIO_MODE_INPUT, .pull_down_en = 1};
    gpio_config(&in);
    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_US_TRIG, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_set_pull_mode(PIN_DHT22, GPIO_PULLUP_ONLY);
    uart_config_t uc = {.baud_rate = 9600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                        .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    uart_driver_install(GPS_UART, 1024, 0, 0, NULL, 0);
    uart_param_config(GPS_UART, &uc);
    uart_set_pin(GPS_UART, PIN_GPS_TX, PIN_GPS_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    g_sens.temp = 24; g_sens.hum = 45; g_sens.lat = 36.8065; g_sens.lon = 10.1815;   // until first fix
}

// fast_only: motion + GPS only (used at 10 Hz for crash detection); full read otherwise
void sensors_read(sensor_data_t *s, bool fast_only) {
    static int64_t last_dht = 0, last_pir = -100000000;
    s->ts = now_ts();
    mpu_read(s);
    gps_poll(s);
    if (fast_only) return;
    int64_t t = esp_timer_get_time();
    if (t - last_dht > 2500000) {                 // DHT22: max 0.5 Hz
        float tc, h;
        if (dht_read(&tc, &h)) { s->temp = 0.7f * s->temp + 0.3f * tc; s->hum = h; }
        last_dht = t;
    }
    s->co_ppm = 0.8f * s->co_ppm + 0.2f * mq7_ppm(adc_mv(0));   // EMA filter
    s->lux = ldr_lux(adc_mv(1));
    s->batt_v = adc_mv(2) * (122.0f / 22.0f) / 1000.0f;
    s->dist_cm = ultrasonic_cm();
    s->pir = gpio_get_level(PIN_PIR);
    if (s->pir) last_pir = t;
    s->occupancy = (t - last_pir) < 60000000;     // presence seen in the last 60 s
    s->engine = gpio_get_level(PIN_IGNITION);
}
