#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define A rover.accessories
static SemaphoreHandle_t lock;
static bool ready, headlight, laser, docking;
static double angle;
static int channels[MAX_OUTPUTS];
static esp_err_t digital(int pin, bool level)
{
    esp_err_t e = gpio_set_level(pin, level);
    return e ? e : gpio_set_direction(pin, GPIO_MODE_OUTPUT);
}
static esp_err_t timer(int id, int hz, int bits)
{
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE,
                             .timer_num = id,
                             .duty_resolution = bits,
                             .freq_hz = hz,
                             .clk_cfg = LEDC_AUTO_CLK};
    return ledc_timer_config(&t);
}
static esp_err_t channel(int pin, int n, int timer_id, unsigned duty)
{
    ledc_channel_config_t c = {.gpio_num = pin,
                               .speed_mode = LEDC_LOW_SPEED_MODE,
                               .channel = n,
                               .timer_sel = timer_id,
                               .duty = duty};
    return ledc_channel_config(&c);
}
static esp_err_t pwm(int n, unsigned duty)
{
    esp_err_t e = ledc_set_duty(LEDC_LOW_SPEED_MODE, n, duty);
    return e ? e : ledc_update_duty(LEDC_LOW_SPEED_MODE, n);
}
static unsigned tilt_duty(double degrees)
{
    const accessory_role *t = &A.tilt;
    double travel = (degrees - t->minimum) / (t->maximum - t->minimum);
    if (t->invert)
        travel = 1 - travel;
    return lround((t->pulse_min + travel * (t->pulse_max - t->pulse_min)) * 16384 / 20000);
}
static unsigned servo_duty(int degrees)
{
    return lround((1000.0 + degrees * 1000.0 / 180) * 16384 / 20000);
}
static esp_err_t position(double degrees)
{
    degrees = fmin(A.tilt.maximum, fmax(A.tilt.minimum, degrees));
    esp_err_t e = pwm(wheel_pwm_channels(&rover.chassis), tilt_duty(degrees));
    if (!e)
        angle = degrees;
    return e;
}
void accessories_init(void)
{
    lock = xSemaphoreCreateMutex();
    if (!lock)
        return;
    if (accessory_validate(&A, &rover.chassis))
        return;
    esp_err_t e = ESP_OK;
    if (A.laser.enabled)
        e = digital(A.laser.pin, A.laser.active_low);
    if (!e && A.headlight.enabled) {
        headlight = A.headlight.initial_on;
        e = digital(A.headlight.pin, headlight ^ A.headlight.active_low);
    }
    if (!e && A.tilt.enabled) {
        angle = A.tilt.home;
        e = timer(1, 50, LEDC_TIMER_14_BIT);
        if (!e)
            e = channel(A.tilt.pin, wheel_pwm_channels(&rover.chassis), 1, tilt_duty(angle));
    }
    int next = wheel_pwm_channels(&rover.chassis) + A.tilt.enabled;
    bool pwm_started = false, servo_started = A.tilt.enabled;
    for (int i = 0; i < A.count && !e; i++) {
        custom_output *o = &A.outputs[i];
        if (!o->enabled)
            continue;
        if (output_is_slider(o->type)) {
            bool servo = o->type == OUTPUT_SERVO;
            if (servo && !servo_started) {
                e = timer(1, 50, LEDC_TIMER_14_BIT);
                servo_started = true;
            }
            if (!servo && !pwm_started) {
                e = timer(2, 1000, LEDC_TIMER_10_BIT);
                pwm_started = true;
            }
            channels[i] = next++;
            if (!e)
                e = channel(o->pin, channels[i], servo ? 1 : 2, 0);
        } else
            e = digital(o->pin, false);
    }
    ready = !e;
    if (e)
        ESP_LOGE("accessories", "Output initialization failed: %s", esp_err_to_name(e));
}
static esp_err_t output_value(int i, int value)
{
    if (A.outputs[i].type == OUTPUT_SERVO)
        return pwm(channels[i], servo_duty(value));
    return A.outputs[i].type == OUTPUT_PWM ? pwm(channels[i], (value * 1024 + 50) / 100)
                                           : gpio_set_level(A.outputs[i].pin, value);
}
void accessories_disconnect(void)
{
    if (!ready)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (A.laser.enabled && !gpio_set_level(A.laser.pin, A.laser.active_low))
        laser = false;
    for (int i = 0; i < A.count; i++)
        if (A.outputs[i].enabled) {
            if (A.outputs[i].type == OUTPUT_SERVO)
                pwm(channels[i], 0);
            else
                output_value(i, 0);
        }
    xSemaphoreGive(lock);
}
void accessories_docking(bool active)
{
    if (!ready || !A.tilt.enabled)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (docking != active) {
        docking = active;
        position(active ? A.tilt.minimum : A.tilt.home);
    }
    xSemaphoreGive(lock);
}
static void light_hello(cJSON *h, const char *key, const accessory_role *r)
{
    cJSON *o = cJSON_AddObjectToObject(h, key);
    cJSON_AddBoolToObject(o, "enabled", ready && r->enabled);
    cJSON_AddBoolToObject(o, "activeLow", r->active_low);
    cJSON_AddBoolToObject(o, "initialOn", r->initial_on);
    cJSON_AddNumberToObject(o, "gpioPin", r->pin);
    cJSON_AddStringToObject(o, "gpioChip", "esp32p4");
}
static void output_id(int i, char id[16]) { snprintf(id, 16, "pin%d", A.outputs[i].pin); }
void accessories_hello(cJSON *h)
{
    light_hello(h, "headlight", &A.headlight);
    light_hello(h, "laser", &A.laser);
    cJSON *t = cJSON_AddObjectToObject(h, "cameraServo");
    const accessory_role *r = &A.tilt;
    cJSON_AddBoolToObject(t, "enabled", ready && r->enabled);
    cJSON_AddBoolToObject(t, "invert", r->invert);
    cJSON_AddBoolToObject(t, "allowRawPulse", false);
    cJSON_AddNumberToObject(t, "pin", r->pin);
    cJSON_AddNumberToObject(t, "freqHz", 50);
    cJSON_AddNumberToObject(t, "cycleLen", 20000);
    cJSON_AddNumberToObject(t, "minAngle", r->minimum);
    cJSON_AddNumberToObject(t, "maxAngle", r->maximum);
    cJSON_AddNumberToObject(t, "homeAngle", r->home);
    cJSON_AddNumberToObject(t, "nudgeDegrees", r->step);
    cJSON_AddNumberToObject(t, "minPulseUs", r->pulse_min);
    cJSON_AddNumberToObject(t, "maxPulseUs", r->pulse_max);
    int active = 0;
    for (int i = 0; i < A.count; i++)
        active += A.outputs[i].enabled;
    if (!ready || !active)
        return;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddItemToArray(cJSON_GetObjectItem(h, "peripherals"), d);
    cJSON_AddStringToObject(d, "id", "gpio");
    cJSON_AddStringToObject(d, "name", "Accessories");
    cJSON *controls = cJSON_AddArrayToObject(d, "controls");
    for (int i = 0; i < A.count; i++) {
        char id[16];
        output_id(i, id);
        const custom_output *o = &A.outputs[i];
        if (!o->enabled)
            continue;
        cJSON *control = cJSON_CreateObject();
        cJSON_AddItemToArray(controls, control);
        cJSON_AddStringToObject(control, "id", id);
        cJSON_AddStringToObject(control, "name", o->name);
        cJSON_AddStringToObject(control, "type", output_is_slider(o->type) ? "slider" : "button");
        if (output_is_slider(o->type)) {
            cJSON_AddNumberToObject(control, "min", 0);
            cJSON_AddNumberToObject(control, "max", o->type == OUTPUT_SERVO ? 180 : 100);
        } else
            cJSON_AddStringToObject(control, "mode", o->type == OUTPUT_TOGGLE ? "toggle" : "momentary");
    }
}
void accessories_state(cJSON *s)
{
    if (!ready)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (A.headlight.enabled)
        cJSON_ReplaceItemInObject(s, "headlightOn", cJSON_CreateBool(headlight));
    if (A.laser.enabled)
        cJSON_ReplaceItemInObject(s, "laserOn", cJSON_CreateBool(laser));
    xSemaphoreGive(lock);
}
static const cJSON *get(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
static const char *execute(const char *type, const cJSON *p)
{
    if (!strcmp(type, "headlight") || !strcmp(type, "laser")) {
        bool head = !strcmp(type, "headlight");
        const accessory_role *r = head ? &A.headlight : &A.laser;
        if (!r->enabled)
            return "Light disabled";
        bool *state = head ? &headlight : &laser;
        const char *a = cJSON_GetStringValue(get(p, "action"));
        bool on;
        if (a && !strcmp(a, "on"))
            on = true;
        else if (a && !strcmp(a, "off"))
            on = false;
        else if (a && !strcmp(a, "toggle"))
            on = !*state;
        else
            return "Expected on, off or toggle";
        if (gpio_set_level(r->pin, on ^ r->active_low))
            return "GPIO write failed";
        *state = on;
        return NULL;
    }
    if (!strcmp(type, "servo")) {
        if (!A.tilt.enabled || docking)
            return "Camera tilt disabled or docking";
        const cJSON *v = get(p, "angle");
        bool relative = !v;
        if (relative)
            v = get(p, "nudge");
        if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble))
            return "Expected angle or nudge in degrees";
        return position(v->valuedouble + (relative ? angle : 0)) ? "Tilt write failed" : NULL;
    }
    const char *dev = cJSON_GetStringValue(get(p, "id")), *control = cJSON_GetStringValue(get(p, "control"));
    if (!dev || strcmp(dev, "gpio") || !control)
        return "Unknown accessory";
    for (int i = 0; i < A.count; i++) {
        char id[16];
        output_id(i, id);
        if (!A.outputs[i].enabled || strcmp(id, control))
            continue;
        const cJSON *v = get(p, "value");
        int n;
        if (output_is_slider(A.outputs[i].type)) {
            bool servo = A.outputs[i].type == OUTPUT_SERVO;
            if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint || v->valueint < 0 || v->valueint > (servo ? 180 : 100))
                return servo ? "Expected 0–180 degrees" : "Expected 0–100";
            n = v->valueint;
        } else {
            if (!cJSON_IsBool(v))
                return "Expected a boolean";
            n = cJSON_IsTrue(v);
        }
        return output_value(i, n) ? "Accessory write failed" : NULL;
    }
    return "Unknown accessory";
}
const char *accessories_command(const cJSON *r)
{
    if (!ready)
        return "Accessories unavailable";
    const char *type = cJSON_GetStringValue(get(r, "type"));
    xSemaphoreTake(lock, portMAX_DELAY);
    const char *err = execute(type, get(r, type));
    xSemaphoreGive(lock);
    return err;
}
