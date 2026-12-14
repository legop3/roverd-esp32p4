#pragma once
#include "driver/i2c_master.h"
#include "protocol.h"

typedef enum { CUE_BOOT, CUE_WIFI, CUE_READY } rover_cue;
void rover_audio_cue(rover_cue cue);
bool rover_audio_init(i2c_master_bus_handle_t bus);
void rover_audio_start(const char *speaker_url);
speaker_settings rover_speaker_get(void);
bool rover_speaker_set(speaker_settings settings);
const char *rover_audio_status(bool playback);
