#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "protocol.h"

static bool set_output(bool value)
{
    fprintf(stderr, "simulated GPIO2 = %d\n", value);
    return true;
}

static void emit(cJSON *message)
{
    if (message) {
        char *json = cJSON_PrintUnformatted(message);
        puts(json);
        cJSON_free(json);
        cJSON_Delete(message);
    } else {
        puts("");
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    rover_channel channel = {
        .name = argv[1], .management = strcmp(argv[2], "management") == 0,
        .accessory = true, .set_output = set_output,
    };
    emit(rover_hello(&channel));
    if (!channel.management) emit(rover_state(&channel));
    char *line = NULL;
    size_t size = 0;
    while (getline(&line, &size, stdin) > 0) {
        cJSON *request = cJSON_Parse(line);
        emit(rover_command(&channel, request));
        cJSON_Delete(request);
    }
    free(line);
}
