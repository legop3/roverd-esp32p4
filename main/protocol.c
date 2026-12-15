#include "protocol.h"
#include <string.h>

static void add_speaker(cJSON *object, const rover_channel *channel)
{
    if (!channel->speaker_get) return;
    speaker_settings settings = channel->speaker_get();
    cJSON *speaker = cJSON_AddObjectToObject(object, "speaker");
    cJSON_AddNumberToObject(speaker, "volume", settings.volume);
    cJSON_AddBoolToObject(speaker, "sync1", settings.sync1);
    cJSON_AddBoolToObject(speaker, "sync2", settings.sync2);
}

cJSON *rover_hello(const rover_channel *channel)
{
    cJSON *hello = cJSON_CreateObject();
    cJSON_AddStringToObject(hello, "type", "hello");
    cJSON_AddStringToObject(hello, "name", channel->name);
    if (channel->management) {
        cJSON *config = channel->config ? channel->config() : cJSON_CreateObject();
        cJSON *schema = channel->schema ? channel->schema() : cJSON_CreateObject();
        if (!channel->config) cJSON_AddStringToObject(config, "name", channel->name);
        if (!channel->schema) {
            cJSON_AddStringToObject(schema, "type", "object");
            cJSON_AddBoolToObject(schema, "readOnly", true);
        }
        cJSON_AddItemToObject(hello, "config", config);
        cJSON_AddItemToObject(hello, "schema", schema);
        cJSON *profiles = cJSON_AddObjectToObject(hello, "profiles");
        cJSON *status = cJSON_AddObjectToObject(hello, "mediaStatus");
        const char *categories[] = {"video", "audioCapture", "audioPlayback"};
        for (unsigned i = 0; i < 3; i++) {
            cJSON_AddArrayToObject(profiles, categories[i]);
            const char *value = "disabled";
            if (i == 0 && channel->video_url && channel->video_status) value = channel->video_status();
            if (i == 1 && channel->mic_url && channel->audio_status) value = channel->audio_status(false);
            if (i == 2 && channel->speaker_url && channel->audio_status) value = channel->audio_status(true);
            cJSON_AddStringToObject(status, categories[i], value);
        }
        cJSON_AddNullToObject(hello, "updateStatus");
    } else {
        cJSON *privacy = cJSON_AddObjectToObject(hello, "private");
        cJSON_AddBoolToObject(privacy, "enabled", channel->private_rover);
        // MRR fills omitted safety overrides with its current private-rover defaults.
        cJSON_AddObjectToObject(privacy, "safety");
        add_speaker(hello, channel);
        if (channel->chassis_hello) channel->chassis_hello(hello);
        if (channel->description) cJSON_AddStringToObject(hello, "description", channel->description);
        if (channel->color) cJSON_AddStringToObject(hello, "color", channel->color);
        if (channel->config || channel->video_url) {
            cJSON *media = cJSON_AddObjectToObject(hello, "media");
            cJSON_AddNumberToObject(media, "rtspPort", 8554);
            const char *categories[] = {"video", "audioCapture", "audioPlayback"};
            const char *urls[] = {channel->video_url, channel->mic_url, channel->speaker_url};
            for (unsigned i = 0; i < 3; i++) {
                cJSON *stream = cJSON_AddObjectToObject(media, categories[i]);
                cJSON_AddBoolToObject(stream, "enabled", urls[i] != NULL);
                cJSON_AddStringToObject(stream, "profile", i == 0 ? "ov5647-h264" : "es8311-opus");
                if (urls[i]) cJSON_AddStringToObject(stream, i == 2 ? "streamUrl" : "publishUrl", urls[i]);
            }
        }
        cJSON_AddArrayToObject(hello,"peripherals");
        if(channel->accessories_hello)channel->accessories_hello(hello);
    }
    return hello;
}

cJSON *rover_state(const rover_channel *channel)
{
    cJSON *message = cJSON_Parse("{\"type\":\"roverState\",\"state\":{"
        "\"help\":{\"needed\":false,\"reason\":\"\"},\"drivingMode\":false,"
        "\"docking\":null,\"docked\":null,\"dockAssist\":null,"
        "\"headlightOn\":null,\"laserOn\":null,\"battery\":{\"percent\":null,"
        "\"charging\":null,\"low\":null,\"critical\":null,\"needsCharge\":null}}}");
    if (channel->chassis_state) channel->chassis_state(cJSON_GetObjectItemCaseSensitive(message,"state"));
    if(channel->accessories_state)channel->accessories_state(cJSON_GetObjectItem(message,"state"));
    add_speaker(cJSON_GetObjectItemCaseSensitive(message, "state"), channel);
    return message;
}

static bool equals(const cJSON *obj, const char *key, const char *expected)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key));
    return value && strcmp(value, expected) == 0;
}

cJSON *rover_command(const rover_channel *channel, const cJSON *request)
{
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "id"));
    if (!id || !*id) return NULL;
    const char *error = "Unsupported command";
    if (channel->management && channel->save_config && equals(request, "type", "config.set"))
        error = channel->save_config(cJSON_GetObjectItemCaseSensitive(request, "config"));
    if (!channel->management && channel->accessories_command &&
        (equals(request,"type","peripheral") || equals(request,"type","headlight") ||
         equals(request,"type","laser") || equals(request,"type","servo")))
        error=channel->accessories_command(request);
    if (!channel->management && channel->speaker_set && equals(request, "type", "speaker")) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(request, "speaker");
        const cJSON *volume = cJSON_GetObjectItemCaseSensitive(p, "volume");
        const cJSON *sync1 = cJSON_GetObjectItemCaseSensitive(p, "sync1");
        const cJSON *sync2 = cJSON_GetObjectItemCaseSensitive(p, "sync2");
        error = "Invalid speaker settings";
        if (cJSON_IsObject(p) && (volume || sync1 || sync2) &&
            (!volume || (cJSON_IsNumber(volume) && volume->valuedouble == volume->valueint &&
                         volume->valueint >= 0 && volume->valueint <= 100)) &&
            (!sync1 || cJSON_IsBool(sync1)) && (!sync2 || cJSON_IsBool(sync2))) {
            speaker_settings settings = channel->speaker_get();
            if (volume) settings.volume = volume->valueint;
            if (sync1) settings.sync1 = cJSON_IsTrue(sync1);
            if (sync2) settings.sync2 = cJSON_IsTrue(sync2);
            error = channel->speaker_set(settings) ? NULL : "Could not save speaker settings";
        }
    }
    if (!channel->management && channel->speaker_url && equals(request, "type", "tts")) error = NULL;
    if (!channel->management && channel->chassis_command && error && strcmp(error,"Unsupported command")==0)
        error = channel->chassis_command(request);
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "type", "ack");
    cJSON_AddStringToObject(ack, "id", id);
    cJSON_AddStringToObject(ack, "status", error ? "error" : "ok");
    if (error) cJSON_AddStringToObject(ack, "error", error);
    return ack;
}
