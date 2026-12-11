#pragma once
#include "cJSON.h"
#include <stdbool.h>

enum { BASE_NONE, BASE_SERVO, BASE_CREATE };
typedef struct {
    int brcPin, urgentMah, warnMah, fullMah;
    int mode, leftPin, rightPin, txPin, rxPin, dockPin, chargePin, bumpLeftPin, bumpRightPin;
    int leftNeutralUs, rightNeutralUs, leftTravelUs, rightTravelUs, maxWheelSpeed, activeLow;
} chassis_config;
#define CHASSIS_DEFAULTS                                                                                     \
    {.brcPin = -1,                                                                                           \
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
const char *chassis_validate(const chassis_config *cfg, bool gpio2);
const char *chassis_set(chassis_config *cfg, const char *key, const char *value);
const char *chassis_parse(chassis_config *cfg, const cJSON *doc);
cJSON *chassis_document(const chassis_config *cfg, bool schema);
