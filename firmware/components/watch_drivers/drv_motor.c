/* Vibration motor: GPIO18, LEDC PWM.
 *
 * GPIO18 is wired to the motor on the ESP32-S3-Touch-AMOLED-2.06 schematic but is
 * absent from the published GPIO table. Driving it high spins the motor; PWM at
 * ~20 kHz keeps the drive inaudible and lets intensity be dialled down.
 */
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "watch_drivers.h"

static const char *TAG = "motor";

#define MOTOR_GPIO       18
#define MOTOR_MODE       LEDC_LOW_SPEED_MODE
#define MOTOR_TIMER      LEDC_TIMER_1
#define MOTOR_CHANNEL    LEDC_CHANNEL_1
#define MOTOR_FREQ_HZ    20000
#define MOTOR_RES        LEDC_TIMER_8_BIT
#define MOTOR_DUTY_MAX   255

typedef struct {
    const uint16_t *steps;   /* alternating on/off milliseconds, 0 terminates */
    uint8_t duty;
} pattern_t;

/* on, off, on, off ... 0 */
/* A coin motor takes 60-100 ms to spin up, so a 40 ms pulse is never felt: the
 * patterns start at 120 ms and go up from there. */
static const uint16_t p_tap[]    = {140, 0};
static const uint16_t p_double[] = {180, 130, 180, 0};
static const uint16_t p_long[]   = {420, 0};
static const uint16_t p_triple[] = {150, 110, 150, 110, 150, 0};
/* Three long buzzes with 500 ms of quiet between them. The quiet matters as much as
 * the buzz: one continuous 1.3 s rumble reads as a glitch, three separate pulses read
 * as "your timer is done". */
static const uint16_t p_alarm[]  = {420, 500, 420, 500, 420, 0};

static const pattern_t k_patterns[WD_HAPTIC_COUNT] = {
    [WD_HAPTIC_TAP]    = {p_tap,    190},
    [WD_HAPTIC_DOUBLE] = {p_double, 200},
    [WD_HAPTIC_LONG]   = {p_long,   210},
    [WD_HAPTIC_TRIPLE] = {p_triple, 200},
    [WD_HAPTIC_ALARM]  = {p_alarm,  210},
};

static bool s_ok;
static uint8_t s_level = 70;   /* percent, set from settings at boot */
static SemaphoreHandle_t s_lock;
static esp_timer_handle_t s_timer;
static const uint16_t *s_cur;
static uint8_t s_duty;
static int s_step;

static void motor_drive(uint8_t duty)
{
    ledc_set_duty(MOTOR_MODE, MOTOR_CHANNEL, duty);
    ledc_update_duty(MOTOR_MODE, MOTOR_CHANNEL);
}

static void step_cb(void *arg)
{
    (void)arg;
    if (!s_cur) {
        motor_drive(0);
        return;
    }
    uint16_t ms = s_cur[s_step];
    if (ms == 0) {
        motor_drive(0);
        s_cur = NULL;
        s_step = 0;
        return;
    }
    /* even steps on, odd steps off */
    motor_drive((s_step % 2 == 0) ? s_duty : 0);
    s_step++;
    esp_timer_start_once(s_timer, (uint64_t)ms * 1000ULL);
}

bool wd_motor_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = MOTOR_MODE,
        .duty_resolution = MOTOR_RES,
        .timer_num = MOTOR_TIMER,
        .freq_hz = MOTOR_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&t) != ESP_OK) {
        ESP_LOGE(TAG, "ledc timer failed");
        return false;
    }
    ledc_channel_config_t c = {
        .gpio_num = MOTOR_GPIO,
        .speed_mode = MOTOR_MODE,
        .channel = MOTOR_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = MOTOR_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    if (ledc_channel_config(&c) != ESP_OK) {
        ESP_LOGE(TAG, "ledc channel failed");
        return false;
    }
    s_lock = xSemaphoreCreateMutex();
    esp_timer_create_args_t a = {.callback = step_cb, .name = "motor"};
    if (esp_timer_create(&a, &s_timer) != ESP_OK) {
        return false;
    }
    s_ok = true;
    ESP_LOGI(TAG, "motor on GPIO%d, %d Hz pwm", MOTOR_GPIO, MOTOR_FREQ_HZ);
    return true;
}

bool wd_motor_ready(void) { return s_ok; }

void wd_motor_set(uint8_t duty)
{
    if (!s_ok) {
        return;
    }
    motor_drive(duty > MOTOR_DUTY_MAX ? MOTOR_DUTY_MAX : duty);
}

void wd_motor_stop(void)
{
    if (!s_ok) {
        return;
    }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cur = NULL;
    s_step = 0;
    esp_timer_stop(s_timer);
    motor_drive(0);
    if (s_lock) xSemaphoreGive(s_lock);
}

void wd_motor_set_level(uint8_t pct)
{
    s_level = pct > 100 ? 100 : pct;
}

static bool s_muted;

void wd_motor_set_muted(bool muted)
{
    s_muted = muted;
    if (muted) {
        wd_motor_stop();   /* do not finish a pattern that is already running */
    }
}

bool wd_motor_muted(void)
{
    return s_muted;
}

void wd_motor_play_urgent(wd_haptic_t p)
{
    /* the alarm is the one sound that must survive sleep mode */
    bool was = s_muted;
    s_muted = false;
    wd_motor_play(p);
    s_muted = was;
}

void wd_motor_play(wd_haptic_t p)
{
    if (!s_ok || p >= WD_HAPTIC_COUNT) {
        return;
    }
    if (s_muted) {
        ESP_LOGD(TAG, "play %d suppressed (muted)", (int)p);
        return;
    }
    ESP_LOGI(TAG, "play %d", (int)p);
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_timer_stop(s_timer);
    s_cur = k_patterns[p].steps;
    /* 0% -> 80 duty (a light tick), 100% -> 255 (full drive) */
    s_duty = (uint8_t)(80 + ((uint16_t)s_level * 175) / 100);
    s_step = 0;
    motor_drive(s_duty);
    esp_timer_start_once(s_timer, (uint64_t)s_cur[0] * 1000ULL);
    s_step = 1;
    if (s_lock) xSemaphoreGive(s_lock);
}
