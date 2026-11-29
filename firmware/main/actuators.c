// Actuators: buzzer + RGB status LED on LEDC PWM (no busy loops → light sleep stays possible),
// fan relay (cabin ventilation) and lights output.
#include <string.h>
#include "driver/ledc.h"
#include "esp_timer.h"
#include "sentinel.h"

app_state_t g_state = {.led = "off", .mode = PM_ACTIVE};
static esp_timer_handle_t s_buz_timer, s_locate_timer;

static void ch_cfg(ledc_channel_t ch, gpio_num_t pin, ledc_timer_t tmr) {
    ledc_channel_config_t c = {.gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = ch,
                               .timer_sel = tmr, .duty = 0, .hpoint = 0};
    ledc_channel_config(&c);
}
static void duty(ledc_channel_t ch, uint32_t d) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, ch, d); ledc_update_duty(LEDC_LOW_SPEED_MODE, ch);
}
static void buz_off(void *arg) { duty(LEDC_CHANNEL_0, 0); g_state.buzzer = false; }
static void locate_off(void *arg) { act_lights(false); }

void act_init(void) {
    ledc_timer_config_t tb = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                              .timer_num = LEDC_TIMER_0, .freq_hz = 2700, .clk_cfg = LEDC_AUTO_CLK};
    ledc_timer_config(&tb);                                  // buzzer @ 2.7 kHz resonance
    ledc_timer_config_t tl = tb; tl.timer_num = LEDC_TIMER_1; tl.freq_hz = 5000;
    ledc_timer_config(&tl);
    ch_cfg(LEDC_CHANNEL_0, PIN_BUZZER, LEDC_TIMER_0);
    ch_cfg(LEDC_CHANNEL_1, PIN_LED_R, LEDC_TIMER_1);
    ch_cfg(LEDC_CHANNEL_2, PIN_LED_G, LEDC_TIMER_1);
    ch_cfg(LEDC_CHANNEL_3, PIN_LED_B, LEDC_TIMER_1);
    gpio_config_t o = {.pin_bit_mask = (1ULL << PIN_FAN_RELAY) | (1ULL << PIN_LIGHTS), .mode = GPIO_MODE_OUTPUT};
    gpio_config(&o);
    esp_timer_create_args_t a = {.callback = buz_off, .name = "buz"};
    esp_timer_create(&a, &s_buz_timer);
    esp_timer_create_args_t b = {.callback = locate_off, .name = "loc"};
    esp_timer_create(&b, &s_locate_timer);
}

void act_buzzer(bool on, uint32_t ms) {
    g_state.buzzer = on;
    duty(LEDC_CHANNEL_0, on ? 512 : 0);
    esp_timer_stop(s_buz_timer);
    if (on && ms) esp_timer_start_once(s_buz_timer, (uint64_t)ms * 1000);
}

void act_led(const char *c) {
    uint32_t r = 0, g = 0, b = 0;
    if (!strcmp(c, "red")) r = 1023; else if (!strcmp(c, "green")) g = 1023; else if (!strcmp(c, "blue")) b = 1023;
    else if (!strcmp(c, "yellow")) { r = 1023; g = 500; }
    duty(LEDC_CHANNEL_1, r / 4); duty(LEDC_CHANNEL_2, g / 4); duty(LEDC_CHANNEL_3, b / 4);   // 25 % brightness = less mA
    strlcpy(g_state.led, c, sizeof(g_state.led));
}

void act_fan(bool on) { gpio_set_level(PIN_FAN_RELAY, on); g_state.fan = on; }
void act_lights(bool on) { gpio_set_level(PIN_LIGHTS, on); g_state.lights = on; }
void act_locate(void) {
    act_buzzer(true, 5000); act_lights(true);
    esp_timer_stop(s_locate_timer); esp_timer_start_once(s_locate_timer, 5000000);
}
