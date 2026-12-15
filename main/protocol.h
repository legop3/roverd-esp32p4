#pragma once

#include <stdbool.h>
#include "cJSON.h"

typedef struct {
    int volume;
    bool sync1, sync2;
} speaker_settings;

typedef struct {
    const char *name, *description, *color;
    cJSON *(*config)(void);
    cJSON *(*schema)(void);
    const char *(*save_config)(const cJSON *doc);
    const char *video_url;
    const char *mic_url, *speaker_url;
    const char *(*audio_status)(bool playback);
    speaker_settings (*speaker_get)(void);
    bool (*speaker_set)(speaker_settings settings);
    const char *(*video_status)(void);
    const char *(*chassis_command)(const cJSON *request);
    void (*chassis_hello)(cJSON *hello);
    void (*chassis_state)(cJSON *state);
    bool management, private_rover;
    void (*accessories_hello)(cJSON *hello);
    void (*accessories_state)(cJSON *state);
    const char *(*accessories_command)(const cJSON *request);
} rover_channel;

cJSON *rover_hello(const rover_channel *channel);
cJSON *rover_state(const rover_channel *channel);
cJSON *rover_command(const rover_channel *channel, const cJSON *request);
