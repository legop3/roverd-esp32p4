#pragma once
#include "cJSON.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    void (*write)(const char *);
    bool (*read)(char *, size_t, bool secret);
    const char *(*save)(const cJSON *draft);
} serial_menu_io;

// Returns true after a successful save. Both JSON trees are owned by the caller.
bool serial_menu(cJSON *schema, cJSON *draft, const serial_menu_io *io);
