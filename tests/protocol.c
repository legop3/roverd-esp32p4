#include <assert.h>
#include <string.h>
#include "protocol.h"

static bool output;
static speaker_settings speaker = {.volume = 45, .sync2 = true};
static speaker_settings get_speaker(void) { return speaker; }
static bool set_speaker(speaker_settings next)
{
    speaker = next;
    return true;
}

static const char *write_pin(const cJSON *request)
{
    output = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(request,"peripheral"),"value"));
    return NULL;
}

static void expect_status(rover_channel *channel, const char *wire, const char *status)
{
    cJSON *request = cJSON_Parse(wire);
    cJSON *reply = rover_command(channel, request);
    assert(!strcmp(cJSON_GetObjectItem(reply, "status")->valuestring, status));
    assert(!strcmp(cJSON_GetObjectItem(reply, "id")->valuestring, "1"));
    cJSON_Delete(request);
    cJSON_Delete(reply);
}

int main(void)
{
    rover_channel c = {.name = "bench", .accessories_command = write_pin};
    cJSON *hello = rover_hello(&c);
    assert(cJSON_IsFalse(cJSON_GetObjectItem(cJSON_GetObjectItem(hello,"private"),"enabled")));
    assert(cJSON_GetArraySize(cJSON_GetObjectItem(hello, "peripherals")) == 0);
    cJSON_Delete(hello);
    c.private_rover = true;
    hello = rover_hello(&c);
    const cJSON *privacy = cJSON_GetObjectItem(hello, "private");
    assert(cJSON_IsTrue(cJSON_GetObjectItem(privacy, "enabled")));
    assert(cJSON_IsObject(cJSON_GetObjectItem(privacy, "safety")));
    cJSON_Delete(hello);
    const char *toggle = "{\"type\":\"peripheral\",\"id\":\"1\",\"peripheral\":"
                         "{\"id\":\"gpio\",\"control\":\"output\",\"value\":true}}";
    expect_status(&c, toggle, "ok");
    assert(output);
    expect_status(&c, "{\"type\":\"drive\",\"id\":\"1\"}", "error");
    assert(!rover_command(&c, NULL));
    c.speaker_get = get_speaker;
    c.speaker_set = set_speaker;
    expect_status(&c, "{\"type\":\"speaker\",\"id\":\"1\",\"speaker\":{\"volume\":0,\"sync1\":true}}", "ok");
    assert(speaker.volume == 0 && speaker.sync1 && speaker.sync2);
    expect_status(&c, "{\"type\":\"speaker\",\"id\":\"1\",\"speaker\":{\"volume\":5.5}}", "error");
    assert(speaker.volume == 0);
    c.management = true;
    expect_status(&c, toggle, "error");
    hello = rover_hello(&c);
    assert(cJSON_IsObject(cJSON_GetObjectItem(hello, "schema")));
    cJSON_Delete(hello);
    cJSON *snapshot = rover_state(&c);
    cJSON *state = cJSON_GetObjectItem(snapshot, "state");
    assert(cJSON_IsFalse(cJSON_GetObjectItem(state, "drivingMode")));
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(state, "speaker"), "sync2")));
    assert(cJSON_IsNull(cJSON_GetObjectItem(cJSON_GetObjectItem(state, "battery"), "percent")));
    cJSON_Delete(snapshot);
}
