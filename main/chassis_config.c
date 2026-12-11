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
                               F(activeLow, 0, 1)};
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
const char *chassis_validate(const chassis_config *c, bool gpio2)
{
    if (c->mode == BASE_NONE)
        return NULL;
    int pins[] = {c->leftPin, c->rightPin, c->dockPin, c->chargePin, c->bumpLeftPin, c->bumpRightPin};
    int count = 6;
    if (c->mode == BASE_CREATE) {
        pins[0] = c->txPin;
        pins[1] = c->rxPin;
        pins[2] = c->brcPin;
        count = 3;
        if (c->fullMah <= c->warnMah || c->warnMah <= c->urgentMah)
            return "Expected fullMah > warnMah > urgentMah";
    }
    unsigned long long used = gpio2 ? 4 : 0;
    for (int i = 0; i < count; i++) {
        int p = pins[i];
        if (p < 0 && i >= 2)
            continue;
        if (!((p >= 2 && p <= 5) || (p >= 20 && p <= 23) || (p >= 26 && p <= 33) || (p >= 46 && p <= 52)))
            return "Select an available expansion header GPIO";
        unsigned long long bit = 1ULL << p;
        if (used & bit)
            return "Chassis GPIO assignment conflicts";
        used |= bit;
    }
    if (c->mode == BASE_SERVO &&
        (!c->leftTravelUs || !c->rightTravelUs || c->leftNeutralUs - abs(c->leftTravelUs) < 500 ||
         c->leftNeutralUs + abs(c->leftTravelUs) > 2500 || c->rightNeutralUs - abs(c->rightTravelUs) < 500 ||
         c->rightNeutralUs + abs(c->rightTravelUs) > 2500))
        return "Invalid servo endpoints";
    return NULL;
}
static const char *legacy_parse(chassis_config *c, const cJSON *doc)
{
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != COUNT + 1)
        return "Expected complete chassis configuration";
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "mode"));
    if (!v || legacy_set(c, "mode", v))
        return "Invalid chassis mode";
    for (size_t i = 0; i < COUNT; i++) {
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
enum presentation { NUMBER, CHECK, MAGNITUDE, REVERSE, PIN, ENABLE };
typedef struct {
    const char *path, *title, *key;
    enum presentation kind;
    int fallback;
} control;
static const control controls[] = {
    {"maxWheelSpeed", "Maximum wheel speed (mm/s)", "maxWheelSpeed", NUMBER, 0},
    {"standalone.left.pin", "Signal GPIO", "leftPin", NUMBER, 0},
    {"standalone.left.neutral", "Stopped pulse (µs)", "leftNeutralUs", NUMBER, 0},
    {"standalone.left.travel", "Pulse change at full speed (µs)", "leftTravelUs", MAGNITUDE, 0},
    {"standalone.left.reverse", "Reverse wheel direction", "leftTravelUs", REVERSE, 0},
    {"standalone.right.pin", "Signal GPIO", "rightPin", NUMBER, 0},
    {"standalone.right.neutral", "Stopped pulse (µs)", "rightNeutralUs", NUMBER, 0},
    {"standalone.right.travel", "Pulse change at full speed (µs)", "rightTravelUs", MAGNITUDE, 0},
    {"standalone.right.reverse", "Reverse wheel direction", "rightTravelUs", REVERSE, 0},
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
const char *chassis_set(chassis_config *c, const char *key, const char *value)
{
    for (size_t i = 0; i < sizeof(controls) / sizeof(*controls); i++) {
        const control *v = &controls[i];
        if (strcmp(key, v->path))
            continue;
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
        const char *labels[] = {"No chassis", "Standalone (two wheel servos)", "Roomba Create 2"};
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
            if (toggle(v))
                cJSON_AddBoolToObject(parent, key, n);
            else
                cJSON_AddNumberToObject(parent, key, n);
        }
    }
    if (schema) {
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
        const cJSON *o = doc;
        while ((dot = strchr(key, '.'))) {
            *dot = 0;
            o = cJSON_GetObjectItemCaseSensitive(o, key);
            key = dot + 1;
        }
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(o, key);
        if (!n) { // Some form versions omit conditionally hidden values.
            if (c->mode == BASE_NONE || (!strncmp(v->path, "standalone.", 11) && c->mode != BASE_SERVO) ||
                (!strncmp(v->path, "create2.", 8) && c->mode != BASE_CREATE) ||
                (v->kind == PIN && *member(c, binding(v)) < 0))
                continue;
            return v->title;
        }
        if (toggle(v) ? !cJSON_IsBool(n) : (!cJSON_IsNumber(n) || n->valuedouble != n->valueint))
            return v->title;
        const char *err = assign(c, v, toggle(v) ? cJSON_IsTrue(n) : n->valueint);
        if (err)
            return err;
    }
    return NULL;
}
