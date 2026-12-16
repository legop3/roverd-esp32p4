#include "chassis_config.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *key;
    size_t offset;
    int min, max;
} field;
#define F(k, a, b) {#k, offsetof(chassis_config, k), a, b}
static const field fields[] = {F(brcPin, -1, 52),
                               F(urgentMah, 0, 65533),
                               F(warnMah, 1, 65534),
                               F(fullMah, 2, 65535),
                               F(leftPin, 0, 52),
                               F(rightPin, 0, 52),
                               F(txPin, 0, 52),
                               F(rxPin, 0, 52),
                               F(dockPin, -1, 52),
                               F(chargePin, -1, 52),
                               F(bumpLeftPin, -1, 52),
                               F(bumpRightPin, -1, 52),
                               F(leftNeutralUs, 1000, 2000),
                               F(rightNeutralUs, 1000, 2000),
                               F(leftTravelUs, -700, 700),
                               F(rightTravelUs, -700, 700),
                               F(maxWheelSpeed, 1, 500),
                               F(activeLow, 0, 1),
                               F(driver, 0, DRIVE_DRV8833),
                               F(ena, 0, 52),
                               F(enb, 0, 52),
                               F(in1, 0, 52),
                               F(in2, 0, 52),
                               F(in3, 0, 52),
                               F(in4, 0, 52), F(voltageMonitor, 0, 1), F(capacityMah, 0, 65535)};
#define COUNT (sizeof(fields) / sizeof(fields[0]))
static const char *modes[] = {"none", "standalone", "create2"};
static int *member(chassis_config *c, const field *f) { return (int *)((char *)c + f->offset); }
static const char *legacy_set(chassis_config *c, const char *k, const char *v)
{
    if (!strcmp(k, "mode")) {
        for (int i = 0; i < 3; i++)
            if (!strcmp(v, modes[i])) {
                c->mode = i;
                return NULL;
            }
        return "Use none, standalone or create2";
    }
    for (size_t i = 0; i < COUNT; i++)
        if (!strcmp(k, fields[i].key)) {
            char *end;
            long n = strtol(v, &end, 10);
            if (!*v || *end || n < fields[i].min || n > fields[i].max)
                return "Chassis setting out of range";
            *member(c, &fields[i]) = n;
            return NULL;
        }
    return "Unknown chassis setting";
}
bool header_pin(int pin)
{
    return (pin >= 2 && pin <= 5) || (pin >= 20 && pin <= 23) || (pin >= 26 && pin <= 33) ||
           (pin >= 46 && pin <= 52);
}
const char *chassis_pins(const chassis_config *c, const char *owners[55])
{
    if (c->mode == BASE_NONE)
        return NULL;
    if (c->mode == BASE_SERVO && c->voltageMonitor)
        owners[49] = "Battery voltage";
    struct assignment {
        int pin;
        const char *name;
    };
    const struct assignment servos[] = {{c->leftPin, "Left wheel"}, {c->rightPin, "Right wheel"}};
    const struct assignment bridge[] = {{c->ena, "ENA"}, {c->enb, "ENB"}, {c->in1, "IN1"},
                                        {c->in2, "IN2"}, {c->in3, "IN3"}, {c->in4, "IN4"}};
    const struct assignment serial[] = {
        {c->txPin, "Roomba TX"}, {c->rxPin, "Roomba RX"}, {c->brcPin, "Roomba BRC"}};
    const struct assignment sensors[] = {{c->dockPin, "Dock contact"},
                                         {c->chargePin, "Charging"},
                                         {c->bumpLeftPin, "Left bumper"},
                                         {c->bumpRightPin, "Right bumper"}};
    const struct assignment *drive = c->mode == BASE_CREATE ? serial : c->driver ? bridge : servos;
    int count = c->mode == BASE_CREATE ? 3 : c->driver ? 6 : 2;
    if (c->mode == BASE_SERVO && c->driver == DRIVE_DRV8833) {
        drive = bridge + 2;  // Only the four bridge inputs are connected.
        count = 4;
    }
    for (int i = 0; i < count + (c->mode == BASE_CREATE ? 0 : 4); i++) {
        struct assignment a = i < count ? drive[i] : sensors[i - count];
        if (a.pin < 0)
            continue;
        if (!header_pin(a.pin))
            return "Select an available expansion header GPIO";
        if (owners[a.pin])
            return "Chassis GPIO assignment conflicts";
        owners[a.pin] = a.name;
    }
    return NULL;
}
const char *chassis_validate(const chassis_config *c)
{
    const char *owners[55] = {0};
    const char *error = chassis_pins(c, owners);
    if (error)
        return error;
    if (c->mode == BASE_CREATE && (c->fullMah <= c->warnMah || c->warnMah <= c->urgentMah))
        return "Expected fullMah > warnMah > urgentMah";
    if (c->mode == BASE_SERVO && !c->driver &&
        (!c->leftTravelUs || !c->rightTravelUs || c->leftNeutralUs - abs(c->leftTravelUs) < 500 ||
         c->leftNeutralUs + abs(c->leftTravelUs) > 2500 || c->rightNeutralUs - abs(c->rightTravelUs) < 500 ||
         c->rightNeutralUs + abs(c->rightTravelUs) > 2500))
        return "Invalid servo endpoints";
    return NULL;
}
static const char *legacy_parse(chassis_config *c, const cJSON *doc)
{
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != offsetof(chassis_config, driver) / sizeof(int))
        return "Expected complete chassis configuration";
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "mode"));
    if (!v || legacy_set(c, "mode", v))
        return "Invalid chassis mode";
    for (size_t i = 0; i < COUNT && fields[i].offset < offsetof(chassis_config, driver); i++) {
        const field *f = &fields[i];
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(doc, f->key);
        if (!cJSON_IsNumber(n) || n->valuedouble != n->valueint || n->valueint < f->min ||
            n->valueint > f->max)
            return f->key;
        *member(c, f) = n->valueint;
    }
    return NULL;
}

// Negative pin values keep disabled inputs out of the hardware setup. Values below -1
// remember a chosen GPIO. Existing settings use -1 for an input never configured.
enum presentation { NUMBER, CHECK, MAGNITUDE, REVERSE, PIN, ENABLE, DRIVER };
typedef struct {
    const char *path, *title, *key;
    enum presentation kind;
    int fallback;
} control;
static const control controls[] = {
    {"maxWheelSpeed", "Maximum wheel speed (mm/s)", "maxWheelSpeed", NUMBER, 0},
    {"standalone.driver", "Wheel motor driver", "driver", DRIVER, 0},
    {"standalone.bridge.ena", "Left speed (ENA) GPIO", "ena", NUMBER, 0},
    {"standalone.bridge.in1", "Left forward (IN1) GPIO", "in1", NUMBER, 0},
    {"standalone.bridge.in2", "Left reverse (IN2) GPIO", "in2", NUMBER, 0},
    {"standalone.bridge.enb", "Right speed (ENB) GPIO", "enb", NUMBER, 0},
    {"standalone.bridge.in3", "Right forward (IN3) GPIO", "in3", NUMBER, 0},
    {"standalone.bridge.in4", "Right reverse (IN4) GPIO", "in4", NUMBER, 0},
    {"standalone.drv8833.ain1", "Left forward (AIN1) GPIO", "in1", NUMBER, 0},
    {"standalone.drv8833.ain2", "Left reverse (AIN2) GPIO", "in2", NUMBER, 0},
    {"standalone.drv8833.bin1", "Right forward (BIN1) GPIO", "in3", NUMBER, 0},
    {"standalone.drv8833.bin2", "Right reverse (BIN2) GPIO", "in4", NUMBER, 0},
    {"standalone.left.pin", "Signal GPIO", "leftPin", NUMBER, 0},
    {"standalone.left.neutral", "Stopped pulse (µs)", "leftNeutralUs", NUMBER, 0},
    {"standalone.left.travel", "Pulse change at full speed (µs)", "leftTravelUs", MAGNITUDE, 0},
    {"standalone.left.reverse", "Reverse wheel direction", "leftTravelUs", REVERSE, 0},
    {"standalone.right.pin", "Signal GPIO", "rightPin", NUMBER, 0},
    {"standalone.right.neutral", "Stopped pulse (µs)", "rightNeutralUs", NUMBER, 0},
    {"standalone.right.travel", "Pulse change at full speed (µs)", "rightTravelUs", MAGNITUDE, 0},
    {"standalone.right.reverse", "Reverse wheel direction", "rightTravelUs", REVERSE, 0},
    {"standalone.inputs.capacityMah", "Rated single-cell capacity (mAh, 0 if unknown)", "capacityMah", NUMBER, 0},
    {"standalone.inputs.voltageMonitor", "Measure battery voltage (GPIO49, 2:1 divider)", "voltageMonitor", CHECK, 0},
    {"standalone.inputs.activeLow", "Switches close to ground (internal pull-ups)", "activeLow", CHECK, 0},
#define INPUT(path, key, pin)                                                                                \
    {path ".enabled", "Enabled", key, ENABLE, pin}, { path ".pin", "Signal GPIO", key, PIN, pin }
    INPUT("standalone.inputs.dock", "dockPin", 22),
    INPUT("standalone.inputs.charge", "chargePin", 23),
    INPUT("standalone.inputs.leftBumper", "bumpLeftPin", 26),
    INPUT("standalone.inputs.rightBumper", "bumpRightPin", 27),
    {"create2.serial.transmit", "P4 transmit GPIO → Roomba RX", "txPin", NUMBER, 0},
    {"create2.serial.receive", "P4 receive GPIO ← Roomba TX", "rxPin", NUMBER, 0},
    INPUT("create2.keepalive", "brcPin", 22),
    {"create2.battery.urgent", "Critical charge (mAh)", "urgentMah", NUMBER, 0},
    {"create2.battery.warn", "Low charge (mAh)", "warnMah", NUMBER, 0},
    {"create2.battery.full", "Full charge (mAh)", "fullMah", NUMBER, 0},
};
static const struct {
    const char *key, *title;
} groups[] = {{"standalone", "Standalone rover"},
              {"bridge", "L298N connections"},
              {"drv8833", "DRV8833 connections"},
              {"left", "Left wheel servo"},
              {"right", "Right wheel servo"},
              {"inputs", "Sensor inputs"},
              {"dock", "Dock contact"},
              {"charge", "Charging detection"},
              {"leftBumper", "Left bumper"},
              {"rightBumper", "Right bumper"},
              {"create2", "Create 2"},
              {"serial", "Roomba serial connection"},
              {"keepalive", "Keep Roomba awake (BRC)"},
              {"battery", "Battery calibration"}};
static const field *binding(const control *v)
{
    for (size_t i = 0; i < COUNT; i++)
        if (!strcmp(v->key, fields[i].key))
            return &fields[i];
    abort();
}
static int selected_pin(int n, int fallback) { return n >= 0 ? n : n == -1 ? fallback : -2 - n; }
static bool toggle(const control *v) { return v->kind == ENABLE || v->kind == CHECK || v->kind == REVERSE; }
static int displayed(const control *v, int n)
{
    switch (v->kind) {
    case ENABLE:
        return n >= 0;
    case PIN:
        return selected_pin(n, v->fallback);
    case MAGNITUDE:
        return abs(n);
    case REVERSE:
        return n < 0;
    default:
        return n;
    }
}
static const char *assign(chassis_config *c, const control *v, int value)
{
    const field *f = binding(v);
    int *n = member(c, f);
    int min = v->kind == PIN ? 0 : v->kind == MAGNITUDE ? 1 : f->min;
    if (toggle(v)) {
        if (value != 0 && value != 1)
            return v->title;
    } else if (value < min || value > f->max)
        return v->title;
    switch (v->kind) {
    case ENABLE: {
        int pin = selected_pin(*n, v->fallback);
        *n = value ? pin : -2 - pin;
        break;
    }
    case PIN:
        *n = *n >= 0 ? value : -2 - value;
        break;
    case MAGNITUDE:
        *n = *n < 0 ? -value : value;
        break;
    case REVERSE:
        *n = value ? -abs(*n) : abs(*n);
        break;
    default:
        *n = value;
    }
    return NULL;
}
static const char *driver_names[] = {"servo", "l298n", "drv8833"};
static const char *driver_labels[] = {"Continuous-rotation servos", "L298N dual H-bridge", "DRV8833 dual H-bridge"};
static const char *select_driver(chassis_config *c, const char *name)
{
    for (int i = DRIVE_SERVO; name && i <= DRIVE_DRV8833; i++)
        if (!strcmp(name, driver_names[i])) {
            c->driver = i;
            return NULL;
        }
    return "Select servo, l298n or drv8833";
}
const char *chassis_set(chassis_config *c, const char *key, const char *value)
{
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); i++) {
        const control *v = &controls[i];
        if (strcmp(key, v->path))
            continue;
        if (v->kind == DRIVER)
            return select_driver(c, value);
        if (toggle(v)) {
            if (!strcmp(value, "on") || !strcmp(value, "true"))
                return assign(c, v, 1);
            if (!strcmp(value, "off") || !strcmp(value, "false"))
                return assign(c, v, 0);
            return "Use on or off";
        }
        char *end;
        long n = strtol(value, &end, 10);
        if (!*value || *end || n < -65535 || n > 65535)
            return v->title;
        return assign(c, v, n);
    }
    return legacy_set(c, key, value);
}
static cJSON *object_schema(cJSON *s, const char *title)
{
    cJSON_AddStringToObject(s, "type", "object");
    cJSON_AddStringToObject(s, "title", title);
    return cJSON_AddObjectToObject(s, "properties");
}
// RJSF resolves these draft-07 dependencies against the current draft. Inactive
// branches stay in formData so switching bases does not discard calibration.
static cJSON *when(cJSON *schema, const char *key, cJSON *value)
{
    cJSON *dependencies = cJSON_GetObjectItemCaseSensitive(schema, "dependencies");
    if (!dependencies)
        dependencies = cJSON_AddObjectToObject(schema, "dependencies");
    cJSON *rule = cJSON_GetObjectItemCaseSensitive(dependencies, key);
    if (!rule) {
        rule = cJSON_AddObjectToObject(dependencies, key);
        cJSON_AddArrayToObject(rule, "oneOf");
    }
    cJSON *branch = cJSON_CreateObject();
    cJSON_AddItemToArray(cJSON_GetObjectItem(rule, "oneOf"), branch);
    cJSON *props = cJSON_AddObjectToObject(branch, "properties"),
          *selector = cJSON_AddObjectToObject(props, key);
    cJSON *options = cJSON_AddArrayToObject(selector, "enum");
    cJSON_AddItemToArray(options, value);
    return props;
}
static void move_branch(cJSON *from, cJSON *to, const char *key)
{
    cJSON_AddItemToObject(to, key, cJSON_DetachItemFromObjectCaseSensitive(from, key));
}
cJSON *chassis_document(const chassis_config *cfg, bool schema)
{
    cJSON *root = cJSON_CreateObject(), *p = schema ? object_schema(root, "Rover base") : root;
    if (schema) {
        cJSON *mode = cJSON_AddObjectToObject(p, "mode");
        cJSON_AddStringToObject(mode, "type", "string");
        cJSON_AddStringToObject(mode, "title", "Connected base");
        const char *labels[] = {"No chassis", "Standalone rover", "Roomba Create 2"};
        cJSON *options = cJSON_AddArrayToObject(mode, "oneOf");
        for (int i = 0; i < 3; i++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddItemToArray(options, o);
            cJSON_AddStringToObject(o, "const", modes[i]);
            cJSON_AddStringToObject(o, "title", labels[i]);
        }
    } else
        cJSON_AddStringToObject(p, "mode", modes[cfg->mode]);
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); i++) {
        const control *v = &controls[i];
        char path[80];
        strcpy(path, v->path);
        char *key = path, *dot;
        cJSON *parent = p, *group = root;
        while ((dot = strchr(key, '.'))) {
            *dot = 0;
            group = cJSON_GetObjectItemCaseSensitive(parent, key);
            if (!group) {
                group = cJSON_AddObjectToObject(parent, key);
                if (schema) {
                    for (size_t j = 0; j < sizeof(groups) / sizeof(*groups); j++)
                        if (!strcmp(groups[j].key, key)) {
                            object_schema(group, groups[j].title);
                            break;
                        }
                }
            }
            parent = schema ? cJSON_GetObjectItem(group, "properties") : group;
            key = dot + 1;
        }
        const field *f = binding(v);
        if (schema) {
            if (v->kind == PIN) {
                when(group, "enabled", cJSON_CreateFalse());
                parent = when(group, "enabled", cJSON_CreateTrue());
            }
            cJSON *leaf = cJSON_AddObjectToObject(parent, key);
            cJSON_AddStringToObject(leaf, "title", v->title);
            if (v->kind == DRIVER) {
                cJSON_AddStringToObject(leaf, "type", "string");
                cJSON *options = cJSON_AddArrayToObject(leaf, "oneOf");
                for (int j = DRIVE_SERVO; j <= DRIVE_DRV8833; j++) {
                    cJSON *option = cJSON_CreateObject();
                    cJSON_AddStringToObject(option, "const", driver_names[j]);
                    cJSON_AddStringToObject(option, "title", driver_labels[j]);
                    cJSON_AddItemToArray(options, option);
                }
                continue;
            }
            cJSON_AddStringToObject(leaf, "type", toggle(v) ? "boolean" : "integer");
            if (!toggle(v)) {
                cJSON_AddNumberToObject(leaf, "minimum",
                                        v->kind == PIN         ? 0
                                        : v->kind == MAGNITUDE ? 1
                                                               : f->min);
                cJSON_AddNumberToObject(leaf, "maximum", f->max);
            }
        } else {
            int n = displayed(v, *(const int *)((const char *)cfg + f->offset));
            if (v->kind == DRIVER)
                cJSON_AddStringToObject(parent, key, driver_names[n]);
            else if (toggle(v))
                cJSON_AddBoolToObject(parent, key, n);
            else
                cJSON_AddNumberToObject(parent, key, n);
        }
    }
    if (schema) {
        cJSON *standalone = cJSON_GetObjectItem(p, "standalone");
        cJSON *props = cJSON_GetObjectItem(standalone, "properties");
        cJSON *servos = when(standalone, "driver", cJSON_CreateString("servo"));
        move_branch(props, servos, "left");
        move_branch(props, servos, "right");
        move_branch(props, when(standalone, "driver", cJSON_CreateString("l298n")), "bridge");
        move_branch(props, when(standalone, "driver", cJSON_CreateString("drv8833")), "drv8833");
        when(root, "mode", cJSON_CreateString("none"));
        for (int i = 1; i <= 2; i++) {
            cJSON *branch = when(root, "mode", cJSON_CreateString(modes[i]));
            cJSON_AddItemToObject(branch, "maxWheelSpeed",
                                  cJSON_Duplicate(cJSON_GetObjectItem(p, "maxWheelSpeed"), true));
            move_branch(p, branch, modes[i]);
        }
        cJSON_DeleteItemFromObject(p, "maxWheelSpeed");
    }
    return root;
}
const char *chassis_parse(chassis_config *c, const cJSON *doc)
{
    if (cJSON_GetObjectItemCaseSensitive(doc, "leftPin"))
        return legacy_parse(c, doc);
    const char *mode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "mode"));
    if (!mode || legacy_set(c, "mode", mode))
        return "Select a rover base";
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); i++) {
        const control *v = &controls[i];
        char path[80];
        strcpy(path, v->path);
        char *key = path, *dot;
        // The two bridge forms use the same four stored input pins. Apply only the selected form.
        if ((!strncmp(path, "standalone.drv8833.", 19) && c->driver != DRIVE_DRV8833) ||
            (!strncmp(path, "standalone.bridge.", 18) && c->driver == DRIVE_DRV8833)) continue;
        const cJSON *o = doc;
        while ((dot = strchr(key, '.'))) {
            *dot = 0;
            o = cJSON_GetObjectItemCaseSensitive(o, key);
            key = dot + 1;
        }
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(o, key);
        if (!n) { // Some form versions omit conditionally hidden values.
            if (!strcmp(v->key, "capacityMah") || !strcmp(v->key, "voltageMonitor") || !strcmp(v->key, "driver") || (!strncmp(v->path, "standalone.bridge.", 18) && !c->driver) ||
                (c->driver &&
                 (!strncmp(v->path, "standalone.left.", 16) || !strncmp(v->path, "standalone.right.", 17))) ||
                c->mode == BASE_NONE || (!strncmp(v->path, "standalone.", 11) && c->mode != BASE_SERVO) ||
                (!strncmp(v->path, "create2.", 8) && c->mode != BASE_CREATE) ||
                (v->kind == PIN && *member(c, binding(v)) < 0))
                continue;
            return v->title;
        }
        if (v->kind == DRIVER) {
            const char *err = select_driver(c, cJSON_GetStringValue(n));
            if (err)
                return err;
            continue;
        }
        if (toggle(v) ? !cJSON_IsBool(n) : (!cJSON_IsNumber(n) || n->valuedouble != n->valueint))
            return v->title;
        const char *err = assign(c, v, toggle(v) ? cJSON_IsTrue(n) : n->valueint);
        if (err)
            return err;
    }
    return NULL;
}
