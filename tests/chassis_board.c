// Isolated fixture firmware. Run only on a bare board with chassis wiring disconnected.
#include "chassis.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "protocol.h"
#include "settings.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void delay(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
static void command(const char *wire, bool ok)
{
    cJSON *r = cJSON_Parse(wire);
    assert(r);
    rover_channel channel = {.chassis_command = chassis_command};
    cJSON *ack = rover_command(&channel, r);
    assert(!strcmp(cJSON_GetObjectItem(ack, "status")->valuestring, ok ? "ok" : "error"));
    cJSON_Delete(ack);
    cJSON_Delete(r);
}
#define DRIVE "{\"type\":\"drive\",\"id\":\"1\",\"driveDirect\":{\"left\":200,\"right\":200}}"
#define UNDOCK "{\"type\":\"undock\",\"id\":\"2\",\"speed\":100}"
static void verify_result(bool ok)
{
    cJSON *r = chassis_result();
    assert(r);
    assert(!strcmp(cJSON_GetObjectItem(r, "id")->valuestring, "2"));
    assert(!strcmp(cJSON_GetObjectItem(r, "status")->valuestring, ok ? "ok" : "error"));
    cJSON_Delete(r);
}
static int pulse_duration(int pin)
{
    int64_t limit = esp_timer_get_time() + 50000;
    while (gpio_get_level(pin) && esp_timer_get_time() < limit) {
    }
    while (!gpio_get_level(pin) && esp_timer_get_time() < limit) {
    }
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(pin) && esp_timer_get_time() < limit) {
    }
    return esp_timer_get_time() - start;
}
static void check_pulse(int pin, int expected)
{
    for (int i = 0; i < 5; i++) {
        int us = pulse_duration(pin);
        if (us >= expected - 30 && us <= expected + 30)
            return;
    }
    printf("PWM pin %d expected %d\n", pin, expected);
    assert(false);
}
static void servo_test(void)
{
    rover.chassis.mode = BASE_SERVO;
    rover.chassis.dockPin = 22;
    rover.chassis.chargePin = 23;
    rover.chassis.bumpLeftPin = 26;
    chassis_init();
    for (int pin = 20; pin <= 21; pin++)
        ESP_ERROR_CHECK(gpio_input_enable(pin));
    ESP_ERROR_CHECK(gpio_set_level(22, 1));
    ESP_ERROR_CHECK(gpio_set_direction(22, GPIO_MODE_INPUT_OUTPUT_OD));
    delay(100);
    check_pulse(20, 1500);
    command(DRIVE, true);
    check_pulse(20, 1900);
    check_pulse(21, 1100);
    chassis_stop();
    check_pulse(20, 1500);
    command(DRIVE, true);
    gpio_set_level(22, 0);
    delay(80);
    check_pulse(21, 1500);
    command(DRIVE, false);
    command(UNDOCK, true);
    delay(200);
    check_pulse(20, 1300);
    gpio_set_level(22, 1);
    delay(100);
    check_pulse(20, 1500);
    verify_result(true);
    gpio_set_level(22, 0);
    delay(100);
    command(UNDOCK, true);
    delay(3350);
    verify_result(false);
    check_pulse(21, 1500);
    cJSON *s = chassis_sensor();
    assert(s &&
           cJSON_IsFalse(cJSON_GetObjectItem(
               cJSON_GetObjectItem(cJSON_GetObjectItem(s, "sensors"), "bumpsAndWheelDrops"), "bumpLeft")));
    cJSON_Delete(s);
}
static void sample(bool dock, int mode, bool valid)
{
    unsigned char f[84] = {19, 81, 100};
    f[3 + 39] = dock ? 2 : 0;
    f[3 + 40] = mode;
    f[3 + 22] = 8;
    f[3 + 23] = 20;
    for (int i = 0; i < 83; i++)
        f[83] -= f[i];
    if (!valid)
        f[83]++;
    assert(uart_write_bytes(UART_NUM_2, f, sizeof(f)) == sizeof(f));
    delay(90);
}
static void output_bytes(const unsigned char *expected, size_t count)
{
    unsigned char buf[256];
    int n = uart_read_bytes(UART_NUM_2, buf, sizeof(buf), pdMS_TO_TICKS(100));
    for (int i = 0; i + (int)count <= n; i++)
        if (!memcmp(buf + i, expected, count))
            return;
    printf("Expected OI opcode %d in %d bytes\n", expected[0], n);
    assert(false);
}
static void create_test(void)
{
    rover.chassis.mode = BASE_CREATE;
    chassis_init();
    uart_config_t u = {.baud_rate = 115200,
                       .data_bits = UART_DATA_8_BITS,
                       .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1,
                       .source_clk = UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_2, &u));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_2, 21, 20, -1, -1));
    ESP_ERROR_CHECK(gpio_input_enable(21));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_2, 2048, 0, 0, NULL, 0));
    sample(false, 3, false);
    command(DRIVE, false);
    sample(false, 3, true);
    command(DRIVE, true);
    output_bytes((unsigned char[]){145, 0, 200, 0, 200}, 5);
    cJSON *s = chassis_sensor();
    assert(cJSON_IsString(cJSON_GetObjectItem(s, "data")));
    cJSON_Delete(s);
    command("{\"id\":\"3\",\"type\":\"motors\",\"motorPwm\":{\"main\":-1,\"side\":2,\"vacuum\":200}}", true);
    output_bytes((unsigned char[]){144, 255, 2, 127}, 4);
    sample(true, 2, true);
    command(DRIVE, false);
    command(UNDOCK, true);
    delay(650);
    output_bytes((unsigned char[]){145, 255, 156, 255, 156}, 5);
    sample(false, 3, true);
    verify_result(true);
    delay(1600);
    command(DRIVE, false);
}
void __wrap_app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0));
    printf("Fixture ready (s/r)\n");
    fflush(stdout);
    unsigned char which;
    do {
        uart_read_bytes(UART_NUM_0, &which, 1, portMAX_DELAY);
    } while (which != 's' && which != 'r');
    if (which == 's')
        servo_test();
    else
        create_test();
    printf("CHASSIS TEST PASS %c\n", which);
    fflush(stdout);
}
