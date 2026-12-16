#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali_scheme.h"
#include "chassis.h"
#include "fuel_gauge.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "nvs.h"
#include "settings.h"
#include <string.h>
#include <sys/time.h>

#define CFG rover.chassis
#define PORT UART_NUM_1
#define FRAME_SIZE 84
static SemaphoreHandle_t mutex;
static bool paused, ready, assist, contactPending, moving;
static int dock = -1, charging = -1, mode = -1, percent = -1, bumpL = -1, bumpR = -1;
static int64_t lastSample, lastRecovery, streamDue;
static unsigned char frame[FRAME_SIZE], latest[FRAME_SIZE];
static size_t filled;
static bool sensorPending;
static int encL, encR, chargeMah;
static bool needsCharge, wheel_load;
static fuel_gauge gauge;
static int pack_mv = -1;
static bool voltage_pending;
static void sample_pack(int64_t t);
static int64_t chargeRetry, waiting, brcNext, dropSince, cliffSince, seekSince;
static int cliffPattern;
static const char *helpReason = "";
static const char *recovery_key(void)
{
    return CFG.mode == BASE_CREATE ? "needsCharge" : "cellNeedsCharge";
}
static void load_recovery(void)
{
    nvs_handle_t handle;
    if (nvs_open("rover-base", NVS_READONLY, &handle) == ESP_OK) {
        uint8_t value = 0;
        nvs_get_u8(handle, recovery_key(), &value);
        needsCharge = value != 0;
        nvs_close(handle);
    }
}
static void recovery_latch(bool value)
{
    if (value == needsCharge)
        return;
    nvs_handle_t handle;
    if (nvs_open("rover-base", NVS_READWRITE, &handle) == ESP_OK) {
        if (nvs_set_u8(handle, recovery_key(), value) == ESP_OK)
            nvs_commit(handle);
        nvs_close(handle);
    }
    needsCharge = value;
}
// Packet 35 codes reported by the MRR-supported Create 2 firmware.
enum { OI_PASSIVE = 2, OI_SAFE = 3, OI_FULL = 4 };
static bool drive_enabled(void) { return mode == OI_SAFE || mode == OI_FULL; }
static int stage, speed;
static int64_t deadline;
static char operation[128], resultId[128];
static const char *resultError, *dockError;
static int64_t now(void) { return esp_timer_get_time() / 1000; }
static int clamp(int n, int low, int high) { return n < low ? low : n > high ? high : n; }
static int be16(const unsigned char *p) { return p[0] * 256 + p[1]; }
static bool transmit(const unsigned char *p, size_t n) { return uart_write_bytes(PORT, p, n) == n; }
static bool opcode(unsigned char n) { return transmit(&n, 1); }
static bool stream(void)
{
    const unsigned char bytes[] = {148, 1, 100};
    return transmit(bytes, sizeof(bytes));
}
static bool pulse(int channel, int us)
{
    unsigned duty = ((unsigned)us * 16384 + 10000) / 20000;
    return ledc_set_duty(LEDC_LOW_SPEED_MODE, channel, duty) == ESP_OK &&
           ledc_update_duty(LEDC_LOW_SPEED_MODE, channel) == ESP_OK;
}
// ENA/ENB carry the PWM. Disable the bridge before changing the direction pair.
static bool bridge_wheel(unsigned channel, int speed)
{
    if (CFG.driver == DRIVE_DRV8833) {
        unsigned first = 2 * channel, active = first + (speed < 0);
        // Force the opposite input low before enabling PWM, including on reversal.
        esp_err_t off = ledc_stop(LEDC_LOW_SPEED_MODE, first + (speed >= 0), 0);
        if (!speed) return ledc_stop(LEDC_LOW_SPEED_MODE, active, 0) == ESP_OK && off == ESP_OK;
        unsigned duty = (unsigned)abs(speed) * 1023 / CFG.maxWheelSpeed;
        return off == ESP_OK && ledc_set_duty(LEDC_LOW_SPEED_MODE, active, duty) == ESP_OK &&
               ledc_update_duty(LEDC_LOW_SPEED_MODE, active) == ESP_OK;
    }
    static int direction[2];
    int forward = channel ? CFG.in3 : CFG.in1;
    int reverse = channel ? CFG.in4 : CFG.in2;
    int sign = (speed > 0) - (speed < 0);
    if (direction[channel] != sign || !speed) {
        if (ledc_stop(LEDC_LOW_SPEED_MODE, channel, 0) != ESP_OK)
            return false;
        if (gpio_set_level(forward, sign > 0) || gpio_set_level(reverse, sign < 0))
            return false;
        direction[channel] = sign;
    }
    if (!speed)
        return true;
    unsigned duty = (unsigned)abs(speed) * 1023 / CFG.maxWheelSpeed;
    return ledc_set_duty(LEDC_LOW_SPEED_MODE, channel, duty) == ESP_OK &&
           ledc_update_duty(LEDC_LOW_SPEED_MODE, channel) == ESP_OK;
}
static bool wheels(int left, int right)
{
    if (CFG.mode == BASE_SERVO) wheel_load = left || right;
    if (CFG.mode == BASE_SERVO && CFG.driver) {
        if (bridge_wheel(0, left) && bridge_wheel(1, right))
            return true;
        bridge_wheel(0, 0);
        bridge_wheel(1, 0);
        return false;
    }
    if (CFG.mode == BASE_SERVO) {
        bool a = pulse(0, CFG.leftNeutralUs + left * CFG.leftTravelUs / CFG.maxWheelSpeed);
        bool b = pulse(1, CFG.rightNeutralUs + right * CFG.rightTravelUs / CFG.maxWheelSpeed);
        return a && b;
    }
    unsigned char bytes[] = {145, (uint16_t)right >> 8, right, (uint16_t)left >> 8, left};
    return transmit(bytes, sizeof(bytes));
}
static bool halt(void)
{
    bool ok = wheels(0, 0);
    if (CFG.mode == BASE_CREATE) {
        unsigned char motors[] = {144, 0, 0, 0};
        return transmit(motors, sizeof(motors)) && ok;
    }
    return ok;
}
static int input(int pin) { return pin < 0 ? -1 : (gpio_get_level(pin) ^ CFG.activeLow); }
static bool fresh(void) { return lastSample && now() - lastSample <= 1500; }
static void beep(bool high)
{
    if (CFG.mode == BASE_CREATE) {
        unsigned char song[] = {140, 3, 1, high ? 84 : 72, 6, 141, 3};
        transmit(song, sizeof(song));
    }
}
static void set_assist(bool active)
{
    if (assist!=active) accessories_docking(active);
    assist=active;
}
static void observe(int contact, int charge, bool stopped)
{
    if (!stage && contact == 1) {
        if (dock != 1) {
            halt();
            contactPending = true;
            if (assist)
                beep(true);
            chargeRetry = now() + 10000;
        } else if (contactPending && stopped && !charge && CFG.mode == BASE_CREATE)
            contactPending = !opcode(143);
        if (charge == 1) {
            if (assist)
                beep(false);
            set_assist(false);
            contactPending = false;
            chargeRetry = now() + 10000;
        } else if (CFG.mode == BASE_CREATE && stopped && now() >= chargeRetry) {
            opcode(143);
            chargeRetry = now() + 10000;
        }
    }
    if (contact != 1) {
        if (dock == 1 && assist)
            beep(false);
        contactPending = false;
    }
    dock = contact;
    charging = charge;
    lastSample = now();
    sensorPending = true;
}
static void accept_frame(void)
{
    int64_t t = now();
    if (lastSample && t - lastSample < 50)
        return;
    const unsigned char *p = frame + 3;
    int left = be16(p + 52), right = be16(p + 54);
    bool comparable = fresh();
    moving = comparable && (left != encL || right != encR);
    encL = left;
    encR = right;
    mode = p[40];
    chargeMah = be16(p + 22);
    int warn = CFG.warnMah, full = CFG.fullMah, urgent = CFG.urgentMah;
    double percentage = chargeMah <= warn ? 10.0 * (chargeMah - urgent) / (warn - urgent)
                                          : 10 + 90.0 * (chargeMah - warn) / (full - warn);
    percent = clamp((int)(percentage + 0.5), 0, 100);
    bool contact = (p[39] & 2) != 0;
    if (!comparable) {
        waiting = dropSince = cliffSince = seekSince = 0;
    }
    if (contact && p[16] == 4) {
        if (!waiting)
            waiting = t;
    } else
        waiting = 0;
    if (chargeMah <= warn)
        recovery_latch(true);
    else if (waiting && t - waiting >= 300000 && 100 * (chargeMah - warn) >= full - warn)
        recovery_latch(false);
    int pattern = !!p[2] + 2 * !!p[3] + 4 * !!p[4] + 8 * !!p[5];
    if (contact || !(p[0] & 12))
        dropSince = 0;
    else if (!dropSince)
        dropSince = t;
    if (contact || !pattern)
        cliffSince = 0;
    else if (!cliffSince || pattern != cliffPattern)
        cliffSince = t;
    cliffPattern = pattern;
    if (contact || mode != OI_PASSIVE || !moving)
        seekSince = 0;
    else if (!seekSince)
        seekSince = t;
    helpReason = dropSince && t - dropSince >= 900000     ? "Wheel drop for 15 minutes"
                 : cliffSince && t - cliffSince >= 600000 ? "Cliff detected for 10 minutes"
                 : seekSince && t - seekSince >= 900000   ? "Seeking dock for 15 minutes"
                                                          : "";
    memcpy(latest, frame, sizeof(latest));
    observe(!!(p[39] & 2), p[16] >= 1 && p[16] <= 4, comparable && !moving);
}
static void receive_byte(unsigned char byte)
{
    frame[filled++] = byte;
    while (filled) {
        if (frame[0] == 19 && (filled < 2 || frame[1] == 81) && (filled < 3 || frame[2] == 100)) {
            if (filled < FRAME_SIZE)
                return;
            unsigned char sum = 0;
            for (int i = 0; i < FRAME_SIZE; i++)
                sum += frame[i];
            if (!sum) {
                accept_frame();
                filled = 0;
                return;
            }
        }
        memmove(frame, frame + 1, --filled);
    }
}
static void finish(const char *error)
{
    if (!halt())
        error = "Wheel stop failed";
    strcpy(resultId, operation);
    resultError = dockError = error;
    stage = 0;
}
static void tick(void)
{
    if (paused)
        return;
    int64_t t = now();
    if (CFG.mode == BASE_SERVO) {
        bumpL = input(CFG.bumpLeftPin);
        bumpR = input(CFG.bumpRightPin);
        observe(input(CFG.dockPin), input(CFG.chargePin), false);
        sample_pack(t);
    } else {
        if (CFG.brcPin >= 0 && t >= brcNext) {
            static bool low;
            low = !low;
            gpio_set_level(CFG.brcPin, !low);
            brcNext = t + (low ? 1000 : 59000);
        }
        unsigned char bytes[512];
        int n = uart_read_bytes(PORT, bytes, sizeof(bytes), 0);
        for (int i = 0; i < n; i++)
            receive_byte(bytes[i]);
        if (!stage && t - lastSample > 5000 && t - lastRecovery > 5000) {
            halt();
            opcode(128);
            streamDue = t + 50;
            lastRecovery = t;
            set_assist(false);
        }
        if (streamDue && t >= streamDue) {
            stream();
            streamDue = 0;
        }
    }
    if (!stage || t < deadline)
        return;
    switch (stage) {
    case 1:
        if (!opcode(143)) {
            finish("Seek dock failed");
            break;
        }
        stage++;
        deadline = t + 100;
        break;
    case 2:
        if (!opcode(132) || !stream()) {
            finish("Full mode failed");
            break;
        }
        stage++;
        deadline = t + 300;
        break;
    case 3:
        if (fresh() && dock == 0) {
            finish(NULL);
            break;
        }
        if (!wheels(-speed, -speed)) {
            finish("Reverse failed");
            break;
        }
        stage++;
        deadline = t;
        lastRecovery = t;
        break;
    case 4:
        if (fresh() && dock == 0)
            finish(NULL);
        else if (t - lastRecovery >= 3000)
            finish("Undocking timed out");
        break;
    }
}
static void controller(void *arg)
{
    for (;;) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        tick();
        xSemaphoreGive(mutex);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
static esp_err_t setup(void)
{
    if (CFG.mode == BASE_CREATE) {
        uart_config_t u = {.baud_rate = 115200,
                           .data_bits = UART_DATA_8_BITS,
                           .parity = UART_PARITY_DISABLE,
                           .stop_bits = UART_STOP_BITS_1,
                           .source_clk = UART_SCLK_DEFAULT};
        esp_err_t e = uart_param_config(PORT, &u);
        if (!e)
            e = uart_set_pin(PORT, CFG.txPin, CFG.rxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        if (!e)
            e = uart_driver_install(PORT, 2048, 0, 0, NULL, 0);
        if (!e && CFG.brcPin >= 0) {
            e = gpio_set_level(CFG.brcPin, 1);
            if (!e)
                e = gpio_set_direction(CFG.brcPin, GPIO_MODE_OUTPUT_OD);
        }
        if (!e) {
            opcode(128);
            streamDue = now() + 50;
            lastRecovery = now();
        }
        return e;
    }
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE,
                                 .duty_resolution = CFG.driver ? LEDC_TIMER_10_BIT : LEDC_TIMER_14_BIT,
                                 .timer_num = LEDC_TIMER_0,
                                 .freq_hz = CFG.driver ? 10000 : 50,
                                 .clk_cfg = LEDC_AUTO_CLK};
    esp_err_t e = ledc_timer_config(&timer);
    int directions[] = {CFG.in1, CFG.in2, CFG.in3, CFG.in4};
    for (int i = 0; i < wheel_pwm_channels(&CFG) && !e; i++) {
        int pin = CFG.driver == DRIVE_DRV8833 ? directions[i] : CFG.driver ? (i ? CFG.enb : CFG.ena) : (i ? CFG.rightPin : CFG.leftPin);
        ledc_channel_config_t ch = {
            .gpio_num = pin,
            .channel = i,
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .timer_sel = LEDC_TIMER_0,
            .duty = CFG.driver ? 0 : (unsigned)(i ? CFG.rightNeutralUs : CFG.leftNeutralUs) * 16384 / 20000};
        e = ledc_channel_config(&ch);
    }
    if (CFG.driver == DRIVE_L298N && !e) {
        for (unsigned i = 0; i < 4 && !e; i++) {
            e = gpio_set_level(directions[i], 0);
            if (!e)
                e = gpio_set_direction(directions[i], GPIO_MODE_OUTPUT);
        }
    }
    int pins[] = {CFG.dockPin, CFG.chargePin, CFG.bumpLeftPin, CFG.bumpRightPin};
    for (int i = 0; i < 4 && !e; i++)
        if (pins[i] >= 0) {
            gpio_config_t pin = {.pin_bit_mask = 1ULL << pins[i],
                                 .mode = GPIO_MODE_INPUT,
                                 .pull_up_en = CFG.activeLow,
                                 .pull_down_en = !CFG.activeLow};
            e = gpio_config(&pin);
        }
    return e;
}
// GPIO49 is ADC2 channel 0 on ESP32-P4. The external equal-resistor divider halves the cell voltage.
static adc_oneshot_unit_handle_t battery_adc;
static adc_cali_handle_t battery_cal;
static void battery_init(void)
{
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_2};
    adc_oneshot_chan_cfg_t input = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_cali_curve_fitting_config_t cal = {.unit_id = ADC_UNIT_2, .chan = ADC_CHANNEL_0,
        .atten = input.atten, .bitwidth = input.bitwidth};
    esp_err_t err = adc_oneshot_new_unit(&unit, &battery_adc);
    if (err == ESP_OK) err = adc_oneshot_config_channel(battery_adc, ADC_CHANNEL_0, &input);
    if (err == ESP_OK) err = adc_cali_create_scheme_curve_fitting(&cal, &battery_cal);
    if (err != ESP_OK) ESP_LOGW("chassis", "Battery monitor unavailable: %s", esp_err_to_name(err));
}
static int battery_sample(void)
{
    int total = 0;
    for (int i = 0; i < 8; i++) {
        int raw, mv;
        if (adc_oneshot_read(battery_adc, ADC_CHANNEL_0, &raw) != ESP_OK ||
            adc_cali_raw_to_voltage(battery_cal, raw, &mv) != ESP_OK) return -1;
        total += mv;
    }
    return (2 * total + 4) / 8;
}
static fuel_profile saved_profile;

static void load_fuel_profile(void)
{
    nvs_handle_t handle;
    if (nvs_open("rover-base", NVS_READONLY, &handle) != ESP_OK) return;
    fuel_profile profile;
    size_t size = sizeof(profile);
    if (nvs_get_blob(handle, "fuel-v1", &profile, &size) == ESP_OK &&
        size == sizeof(profile) && profile.drive_sag_mv <= 200 && profile.charge_lift_mv <= 200)
        gauge.profile = saved_profile = profile;
    nvs_close(handle);
}

static void save_fuel_profile(int64_t now_ms)
{
    static int64_t next_write;
    if (now_ms < next_write ||
        (abs(gauge.profile.drive_sag_mv - saved_profile.drive_sag_mv) < 4 &&
         abs(gauge.profile.charge_lift_mv - saved_profile.charge_lift_mv) < 4)) return;
    next_write = now_ms + 600000;
    nvs_handle_t handle;
    if (nvs_open("rover-base", NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_set_blob(handle, "fuel-v1", &gauge.profile, sizeof(gauge.profile)) == ESP_OK &&
        nvs_commit(handle) == ESP_OK) saved_profile = gauge.profile;
    nvs_close(handle);
}
static void sample_pack(int64_t t)
{
    static int64_t next;
    if (!battery_cal || t < next) return;
    next = t + 1000;
    pack_mv = battery_sample();
    voltage_pending = pack_mv >= 0;
    fuel_sample(&gauge, pack_mv, charging == 1, wheel_load);
    save_fuel_profile(t);
    if (gauge.count >= 5 && gauge.low) recovery_latch(true);
    if (needsCharge && gauge.count >= 5 && gauge.percent >= 20 && !wheel_load &&
        (CFG.dockPin < 0 || dock == 1) && charging != 1) {
        if (!waiting) waiting = t;
        if (t - waiting >= 300000) recovery_latch(false);
    } else waiting = 0;
}
void chassis_init(void)
{
    if (CFG.mode == BASE_NONE)
        return;
    mutex = xSemaphoreCreateMutex();
    if (!mutex)
        return;
    if (chassis_validate(&CFG) || setup() != ESP_OK) {
        ESP_LOGE("chassis", "Hardware setup failed");
        return;
    }
    load_recovery();
    if (CFG.mode == BASE_SERVO && CFG.voltageMonitor) {
        load_fuel_profile();
        battery_init();
    }
    ready = true;
    if (xTaskCreate(controller, "chassis", 4096, NULL, 6, NULL) != pdPASS) {
        halt();
        ready = false;
    }
}
void chassis_stop(void)
{
    if (!ready)
        return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (!stage)
        halt();
    set_assist(false);
    xSemaphoreGive(mutex);
}
bool chassis_pause(void)
{
    if (!ready)
        return true;
    xSemaphoreTake(mutex, portMAX_DELAY);
    bool allowed = !stage;
    if (allowed) {
        halt();
        paused = true;
    }
    xSemaphoreGive(mutex);
    return allowed;
}
void chassis_resume(void)
{
    if (ready) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        paused = false;
        xSemaphoreGive(mutex);
    }
}
static cJSON *get(const cJSON *o, const char *s) { return cJSON_GetObjectItemCaseSensitive(o, s); }
static bool integer(const cJSON *o, const char *key, int *out)
{
    const cJSON *n = get(o, key);
    if (!cJSON_IsNumber(n) || n->valuedouble != n->valueint)
        return false;
    *out = n->valueint;
    return true;
}
static const char *execute(const cJSON *r, const char *type)
{
    bool ok = false, create = CFG.mode == BASE_CREATE;
    if (paused)
        return "Configuration save in progress";
    if (stage)
        return NULL;
    if (!strcmp(type, "drive")) {
        int l, h;
        const cJSON *d = get(r, "driveDirect");
        if (!integer(d, "left", &l) || !integer(d, "right", &h))
            return "Expected integer wheel speeds";
        if (create && (!fresh() || !drive_enabled()) && (l || h))
            return "Waiting for drive-enabled Roomba telemetry";
        int max = assist ? clamp(CFG.maxWheelSpeed, 1, 60) : CFG.maxWheelSpeed;
        if (dock == 1 && (l || h))
            return "Motion blocked while docked";
        ok = wheels(clamp(l, -max, max), clamp(h, -max, max));
    } else if (!strcmp(type, "autoDock") && create) {
        set_assist(false);
        dockError = NULL;
        ok = opcode(143);
    } else if (!strcmp(type, "cancelDocking")) {
        set_assist(false);
        dockError = NULL;
        ok = halt();
    } else if (!strcmp(type, "dockAssist")) {
        if (!fresh() || dock < 0)
            return "Dock contact sensor unavailable";
        if (dock == 1)
            return NULL;
        ok = halt();
        if (ok) {
            beep(true);
            set_assist(true);
            dockError = NULL;
        }
    } else if (!strcmp(type, "undock")) {
        if (!fresh() || dock < 0)
            return "Dock contact sensor unavailable";
        const char *id = cJSON_GetStringValue(get(r, "id"));
        if (!id || strlen(id) >= sizeof(operation) || *resultId)
            return "Undock result pending or ID too long";
        int v = CFG.maxWheelSpeed;
        if (get(r, "speed") && !integer(r, "speed", &v))
            return "Expected integer backoff speed";
        ok = halt() && (!create || (opcode(128) && stream()));
        if (ok) {
            speed = clamp(v, 1, CFG.maxWheelSpeed);
            strcpy(operation, id);
            stage = create ? 1 : 3;
            deadline = now() + 100;
            set_assist(false);
            dockError = NULL;
        }
    } else if (create && !strcmp(type, "motors")) {
        int main, side, vac;
        const cJSON *p = get(r, "motorPwm");
        if (!integer(p, "main", &main) || !integer(p, "side", &side) || !integer(p, "vacuum", &vac))
            return "Expected three integer PWM values";
        if ((!fresh() || dock == 1) && (main || side || vac))
            return "Motor motion blocked";
        unsigned char b[] = {144, clamp(main, -127, 127), clamp(side, -127, 127), clamp(vac, 0, 127)};
        ok = transmit(b, sizeof(b));
    } else if (create && !strcmp(type, "sensorStream")) {
        const cJSON *enable = get(get(r, "sensorStream"), "enable");
        if (!cJSON_IsBool(enable))
            return "Expected enable flag";
        ok = !cJSON_IsTrue(enable) || stream();
    } else if (create && !strcmp(type, "song")) {
        const cJSON *p = get(r, "song"), *notes = get(p, "notes");
        int n = cJSON_GetArraySize(notes), slot = 0;
        if (!cJSON_IsArray(notes) || n < 1 || n > 16 || (get(p, "slot") && !integer(p, "slot", &slot)) ||
            slot < 0 || slot > 4)
            return "Invalid song";
        unsigned char b[37] = {140, slot, n};
        for (int i = 0; i < n; i++) {
            int note, duration;
            const cJSON *item = cJSON_GetArrayItem(notes, i);
            if (!integer(item, "note", &note) || !integer(item, "duration", &duration))
                return "Invalid note";
            b[3 + i * 2] = clamp(note, 31, 127);
            b[4 + i * 2] = clamp(duration, 1, 255);
        }
        b[3 + n * 2] = 141;
        b[4 + n * 2] = slot;
        ok = transmit(b, 5 + n * 2);
    } else if (create && !strcmp(type, "raw")) {
        unsigned char b[256];
        size_t n;
        const char *raw = cJSON_GetStringValue(get(r, "raw"));
        if (!raw || mbedtls_base64_decode(b, sizeof(b), &n, (const unsigned char *)raw, strlen(raw)) || !n)
            return "Invalid OI data";
        if (dock == 1 && !(n == 1 && (b[0] == 128 || b[0] == 131 || b[0] == 132 || b[0] == 143)))
            return "Raw command blocked while docked";
        set_assist(false);
        ok = transmit(b, n);
        if (ok && n == 1 && (b[0] == 128 || b[0] == 131 || b[0] == 132))
            ok = stream();
    } else
        return "Unsupported chassis command";
    return ok ? NULL : "Chassis write failed";
}
const char *chassis_command(const cJSON *r)
{
    const char *t = cJSON_GetStringValue(get(r, "type"));
    if (!t || !ready)
        return "Chassis unavailable";
    xSemaphoreTake(mutex, portMAX_DELAY);
    const char *err = execute(r, t);
    xSemaphoreGive(mutex);
    return err;
}
static void flag(cJSON *o, const char *key, int val)
{
    cJSON_ReplaceItemInObjectCaseSensitive(o, key, val < 0 ? cJSON_CreateNull() : cJSON_CreateBool(val));
}
void chassis_hello(cJSON *hello)
{
    if (!ready)
        return;
    cJSON_AddNumberToObject(hello, "maxWheelSpeed", CFG.maxWheelSpeed);
    if (CFG.mode == BASE_CREATE) {
        cJSON *b = cJSON_AddObjectToObject(hello, "battery");
        cJSON_AddNumberToObject(b, "full", CFG.fullMah);
        cJSON_AddNumberToObject(b, "warn", CFG.warnMah);
        cJSON_AddNumberToObject(b, "urgent", CFG.urgentMah);
    }
}
void chassis_state(cJSON *s)
{
    if (!ready)
        return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    bool good = fresh(), create = CFG.mode == BASE_CREATE;
    flag(s, "drivingMode", create ? (good ? drive_enabled() : -1) : 1);
    flag(s, "dockAssist", create || CFG.dockPin >= 0 ? assist : -1);
    flag(s, "docked", good ? dock : -1);
    flag(s, "docking", create && good ? mode == OI_PASSIVE && !dock && moving : -1);
    cJSON *bat = get(s, "battery");
    flag(bat, "charging", good ? charging : -1);
    if (!create && good && gauge.count >= 5) {
        cJSON_ReplaceItemInObject(bat, "percent", cJSON_CreateNumber(gauge.percent));
        flag(bat, "low", gauge.low);
        flag(bat, "critical", gauge.critical);
        flag(bat, "needsCharge", needsCharge);
    }
    if (create && good && percent >= 0) {
        cJSON_ReplaceItemInObject(bat, "percent", cJSON_CreateNumber(percent));
        flag(bat, "low", chargeMah <= CFG.warnMah);
        flag(bat, "critical", chargeMah <= CFG.urgentMah);
        flag(bat, "needsCharge", needsCharge);
    }
    cJSON *help = get(s, "help");
    flag(help, "needed", *helpReason != 0);
    cJSON_ReplaceItemInObject(help, "reason", cJSON_CreateString(helpReason));
    cJSON *d = cJSON_AddObjectToObject(s, "dockingStatus");
    const char *phase = stage                                    ? "undocking"
                        : !good                                  ? "unknown"
                        : charging == 1                          ? "charging"
                        : dock == 1                              ? "docked"
                        : assist                                 ? "assisting"
                        : create && mode == OI_PASSIVE && moving ? "seeking"
                        : dock < 0                               ? "unknown"
                                                                 : "idle";
    cJSON_AddStringToObject(d, "phase", phase);
    cJSON_AddBoolToObject(d, "movementLocked", stage || dock == 1 || (create && (!good || !drive_enabled())));
    cJSON_AddBoolToObject(d, "cameraLocked", assist);
    if (dockError) {
        cJSON *e = cJSON_AddObjectToObject(d, "error");
        cJSON_AddStringToObject(e, "code", "undock");
        cJSON_AddStringToObject(e, "message", dockError);
    } else
        cJSON_AddNullToObject(d, "error");
    xSemaphoreGive(mutex);
}
cJSON *chassis_sensor(void)
{
    if (!ready)
        return NULL;
    xSemaphoreTake(mutex, portMAX_DELAY);
    cJSON *r = NULL;
    int mv = voltage_pending && fresh() ? pack_mv : -1;
    voltage_pending = false;
    if ((mv >= 0 || (sensorPending && fresh())) && (mv >= 0 || CFG.mode == BASE_CREATE || bumpL >= 0 || bumpR >= 0)) {
        r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "type", "sensor");
        struct timeval tv;
        gettimeofday(&tv, NULL);
        if (tv.tv_sec > 1600000000)
            cJSON_AddNumberToObject(r, "ts", tv.tv_sec * 1000.0 + tv.tv_usec / 1000);
        if (CFG.mode == BASE_CREATE) {
            unsigned char data[120];
            size_t len;
            mbedtls_base64_encode(data, sizeof(data), &len, latest, sizeof(latest));
            cJSON_AddStringToObject(r, "data", (char *)data);
        } else {
            cJSON *s = cJSON_AddObjectToObject(r, "sensors");
            if (mv >= 0) {
                cJSON_AddNumberToObject(s, "voltageMv", mv);
                if (CFG.capacityMah && gauge.count >= 5) {
                    cJSON_AddNumberToObject(s, "batteryCapacityMah", CFG.capacityMah);
                    cJSON_AddNumberToObject(s, "batteryChargeMah", (CFG.capacityMah * gauge.percent + 50) / 100);
                }
            }
            cJSON *b = bumpL >= 0 || bumpR >= 0 ? cJSON_AddObjectToObject(s, "bumpsAndWheelDrops") : NULL;
            if (bumpL >= 0)
                cJSON_AddBoolToObject(b, "bumpLeft", bumpL);
            if (bumpR >= 0)
                cJSON_AddBoolToObject(b, "bumpRight", bumpR);
        }
    }
    sensorPending = false;
    xSemaphoreGive(mutex);
    return r;
}
cJSON *chassis_result(void)
{
    if (!ready)
        return NULL;
    xSemaphoreTake(mutex, portMAX_DELAY);
    cJSON *r = NULL;
    if (*resultId) {
        r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "type", "commandResult");
        cJSON_AddStringToObject(r, "id", resultId);
        cJSON_AddStringToObject(r, "status", resultError ? "error" : "ok");
        if (resultError)
            cJSON_AddStringToObject(r, "error", resultError);
        *resultId = 0;
    }
    xSemaphoreGive(mutex);
    return r;
}
