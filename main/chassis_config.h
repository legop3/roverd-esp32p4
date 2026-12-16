#pragma once
#include "cJSON.h"
#include <stdbool.h>

enum { BASE_NONE, BASE_SERVO, BASE_CREATE };
enum { DRIVE_SERVO, DRIVE_L298N, DRIVE_DRV8833 };
typedef struct {
    int brcPin, urgentMah, warnMah, fullMah;
    int mode, leftPin, rightPin, txPin, rxPin, dockPin, chargePin, bumpLeftPin, bumpRightPin;
    int leftNeutralUs, rightNeutralUs, leftTravelUs, rightTravelUs, maxWheelSpeed, activeLow;
    int driver, ena, enb, in1, in2, in3, in4;
    int voltageMonitor, capacityMah;
} chassis_config;
static inline int wheel_pwm_channels(const chassis_config *c)
{
    return c->mode == BASE_SERVO ? (c->driver == DRIVE_DRV8833 ? 4 : 2) : 0;
}
#define CHASSIS_DEFAULTS                                                                                     \
    {.ena = 20,                                                                                              \
     .enb = 21,                                                                                              \
     .in1 = 28,                                                                                              \
     .in2 = 29,                                                                                              \
     .in3 = 30,                                                                                              \
     .in4 = 31,                                                                                              \
     .brcPin = -1,                                                                                           \
     .urgentMah = 1650,                                                                                      \
     .warnMah = 1700,                                                                                        \
     .fullMah = 2068,                                                                                        \
     .leftPin = 20,                                                                                          \
     .rightPin = 21,                                                                                         \
     .txPin = 20,                                                                                            \
     .rxPin = 21,                                                                                            \
     .dockPin = -1,                                                                                          \
     .chargePin = -1,                                                                                        \
     .bumpLeftPin = -1,                                                                                      \
     .bumpRightPin = -1,                                                                                     \
     .leftNeutralUs = 1500,                                                                                  \
     .rightNeutralUs = 1500,                                                                                 \
     .leftTravelUs = 400,                                                                                    \
     .rightTravelUs = -400,                                                                                  \
     .maxWheelSpeed = 200,                                                                                   \
     .activeLow = 1}
const char *chassis_validate(const chassis_config *cfg);
const char *chassis_set(chassis_config *cfg, const char *key, const char *value);
const char *chassis_parse(chassis_config *cfg, const cJSON *doc);
cJSON *chassis_document(const chassis_config *cfg, bool schema);

bool header_pin(int pin);
const char *chassis_pins(const chassis_config *cfg,const char *owners[55]);
