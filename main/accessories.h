#pragma once
#include "chassis_config.h"

#define MAX_OUTPUTS 12
enum output_type { OUTPUT_TOGGLE, OUTPUT_MOMENTARY, OUTPUT_PWM, OUTPUT_SERVO, OUTPUT_TYPE_COUNT };
static inline bool output_is_slider(int type)
{
    return type == OUTPUT_PWM || type == OUTPUT_SERVO;
}
typedef struct {
    bool enabled, active_low, initial_on, invert;
    int pin, minimum, maximum, home, step, pulse_min, pulse_max;
} accessory_role;
typedef struct {
    char name[41];
    int pin, type;
    bool enabled;
} custom_output;
typedef struct {
    accessory_role headlight, laser, tilt;
    int count;
    custom_output outputs[MAX_OUTPUTS];
} accessory_config;
#define ACCESSORY_DEFAULTS                                                                                   \
    {.headlight.pin = 2,                                                                                     \
     .laser.pin = 3,                                                                                         \
     .tilt = {.pin = 4,                                                                                      \
              .minimum = -45,                                                                                \
              .maximum = 45,                                                                                 \
              .home = 0,                                                                                     \
              .step = 5,                                                                                     \
              .pulse_min = 1000,                                                                             \
              .pulse_max = 2000}}

cJSON *accessory_document(const accessory_config *c);
cJSON *accessory_schema(const accessory_config *c, const chassis_config *base);
const char *accessory_parse(accessory_config *c, const cJSON *doc);
const char *accessory_set(accessory_config *c, const char *path, const char *value);
const char *accessory_validate(const accessory_config *c, const chassis_config *base);
void accessories_init(void);
void accessories_disconnect(void);
void accessories_docking(bool active);
void accessories_hello(cJSON *hello);
void accessories_state(cJSON *state);
const char *accessories_command(const cJSON *request);
