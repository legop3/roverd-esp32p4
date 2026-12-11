#pragma once
#include "cJSON.h"
#include <stdbool.h>
void chassis_init(void);
void chassis_stop(void);
bool chassis_pause(void);
void chassis_resume(void);
const char *chassis_command(const cJSON *request);
void chassis_hello(cJSON *hello);
void chassis_state(cJSON *state);
cJSON *chassis_sensor(void);
cJSON *chassis_result(void);
