#pragma once
#include "accessories.h"
#include <stdbool.h>

typedef struct {
    char name[65], description[161], color[8], host[128], ssid[33], password[65];
    bool video, mic, speaker;
    chassis_config chassis;
    int camera_fps, camera_kbps, rotation, mic_gain_db, mic_kbps;
    accessory_config accessories;
    int saturation, contrast, exposure_target;
    bool private_rover;
} rover_settings;

// Read-only after startup. Configuration writes take effect at the next boot.
extern rover_settings rover;
void settings_init(void);
void settings_console_start(void);
cJSON *settings_public(void);
cJSON *settings_schema(void);
const char *settings_save_management(const cJSON *doc);
