#include "accessories.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *kinds[] = {"toggle", "momentary", "pwm", "servo"};
static const char *keys[] = {"headlight", "laser", "tilt"};
static const char *titles[] = {"Headlight", "Laser", "Camera tilt"};
static const cJSON *get(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}
static const accessory_role *role(const accessory_config *c, int i)
{
    return i == 0 ? &c->headlight : i == 1 ? &c->laser : &c->tilt;
}

enum { LIGHT = 1, LASER = 2, TILT = 4, ALL = 7 };
typedef struct {
    const char *key, *title;
    size_t offset;
    int mask, lo, hi;
    bool boolean;
} field;
#define B(k, t, m, a) {k, t, offsetof(accessory_role, m), a, 0, 1, true}
#define N(k, t, m, a, l, h) {k, t, offsetof(accessory_role, m), a, l, h, false}
static const field fields[] = {B("enabled", "Enabled", enabled, ALL),
                               N("pin", "Signal GPIO", pin, ALL, 0, 54),
                               B("activeLow", "Active-low output", active_low, LIGHT | LASER),
                               B("initialOn", "On at startup", initial_on, LIGHT),
                               B("invert", "Reverse tilt direction", invert, TILT),
                               N("minAngle", "Minimum angle (°)", minimum, TILT, -180, 180),
                               N("maxAngle", "Maximum angle (°)", maximum, TILT, -180, 180),
                               N("homeAngle", "Home angle (°)", home, TILT, -180, 180),
                               N("nudgeDegrees", "Nudge size (°)", step, TILT, 1, 180),
                               N("minPulseUs", "Minimum pulse (µs)", pulse_min, TILT, 500, 2500),
                               N("maxPulseUs", "Maximum pulse (µs)", pulse_max, TILT, 500, 2500)};
#define NF (sizeof(fields) / sizeof(*fields))
static bool integer(const cJSON *v, int lo, int hi)
{
    return cJSON_IsNumber(v) && v->valuedouble == v->valueint && v->valueint >= lo && v->valueint <= hi;
}
static int read_field(const accessory_role *r, const field *f)
{
    const char *p = (const char *)r + f->offset;
    return f->boolean ? *(const bool *)p : *(const int *)p;
}
cJSON *accessory_document(const accessory_config *c)
{
    cJSON *d = cJSON_CreateObject();
    for (int i = 0; i < 3; i++) {
        cJSON *obj = cJSON_AddObjectToObject(d, keys[i]);
        for (size_t j = 0; j < NF; j++) {
            const field *f = &fields[j];
            if (!(f->mask & (1 << i)))
                continue;
            int n = read_field(role(c, i), f);
            if (f->boolean)
                cJSON_AddBoolToObject(obj, f->key, n);
            else
                cJSON_AddNumberToObject(obj, f->key, n);
        }
    }
    cJSON *array = cJSON_AddArrayToObject(d, "outputs");
    for (int i = 0; i < c->count; i++) {
        const custom_output *o = &c->outputs[i];
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddItemToArray(array, obj);
        cJSON_AddBoolToObject(obj, "enabled", o->enabled);
        cJSON_AddStringToObject(obj, "name", o->name);
        cJSON_AddNumberToObject(obj, "pin", o->pin);
        cJSON_AddStringToObject(obj, "type", kinds[o->type]);
    }
    return d;
}
static const char *claim(const char **owners, int pin, const char *name)
{
    if (!header_pin(pin))
        return "Select an exposed output GPIO";
    if (owners[pin])
        return owners[pin];
    owners[pin] = name;
    return NULL;
}
static const char *assignments(const accessory_config *c, const chassis_config *base, const char **owners)
{
    const char *err = chassis_pins(base, owners);
    if (err)
        return err;
    for (int i = 0; i < 3; i++)
        if (role(c, i)->enabled && (err = claim(owners, role(c, i)->pin, titles[i])))
            return err;
    int pwm = 0;
    for (int i = 0; i < c->count; i++) {
        const custom_output *o = &c->outputs[i];
        if (!o->enabled)
            continue;
        if ((err = claim(owners, o->pin, o->name)))
            return err;
        if (output_is_slider(o->type) && ++pwm > 8 - 2 * (base->mode == BASE_SERVO) - c->tilt.enabled)
            return "All hardware PWM channels are assigned";
    }
    return NULL;
}
const char *accessory_validate(const accessory_config *c, const chassis_config *base)
{
    const accessory_role *t = &c->tilt;
    if (t->enabled && (t->minimum >= t->maximum || t->home < t->minimum || t->home > t->maximum ||
                       t->pulse_min >= t->pulse_max))
        return "Check camera tilt angle and pulse limits";
    const char *owners[55] = {0};
    const char *err = assignments(c, base, owners);
    if (err) {
        static _Thread_local char message[96];
        snprintf(message, sizeof(message), "Accessory pin or PWM conflict: %s", err);
        return message;
    }
    return NULL;
}
static cJSON *property(cJSON *p, const char *k, const char *type, const char *title)
{
    cJSON *s = cJSON_AddObjectToObject(p, k);
    cJSON_AddStringToObject(s, "type", type);
    cJSON_AddStringToObject(s, "title", title);
    return s;
}
static void pins(cJSON *s, const char **owners)
{
    cJSON *a = cJSON_AddArrayToObject(s, "oneOf");
    for (int pin = 0; pin < 55; pin++)
        if (header_pin(pin)) {
            char label[80];
            snprintf(label, sizeof(label), "GPIO%d%s%s", pin, owners[pin] ? " — " : "",
                     owners[pin] ? owners[pin] : "");
            cJSON *o = cJSON_CreateObject();
            cJSON_AddItemToArray(a, o);
            cJSON_AddNumberToObject(o, "const", pin);
            cJSON_AddStringToObject(o, "title", label);
        }
}
cJSON *accessory_schema(const accessory_config *c, const chassis_config *base)
{
    const char *owners[55] = {0};
    assignments(c, base, owners);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "object");
    cJSON_AddStringToObject(root, "title", "Accessories");
    cJSON *p = cJSON_AddObjectToObject(root, "properties");
    for (int i = 0; i < 3; i++) {
        cJSON *s = property(p, keys[i], "object", titles[i]),
              *props = cJSON_AddObjectToObject(s, "properties");
        property(props, "enabled", "boolean", "Enabled");
        cJSON *cond = cJSON_AddObjectToObject(cJSON_AddObjectToObject(s, "if"), "properties");
        cJSON_AddBoolToObject(cJSON_AddObjectToObject(cond, "enabled"), "const", true);
        props = cJSON_AddObjectToObject(cJSON_AddObjectToObject(s, "then"), "properties");
        for (size_t j = 1; j < NF; j++) {
            const field *f = &fields[j];
            if (!(f->mask & (1 << i)))
                continue;
            cJSON *v = property(props, f->key, f->boolean ? "boolean" : "integer", f->title);
            if (j == 1)
                pins(v, owners);
            else if (!f->boolean) {
                cJSON_AddNumberToObject(v, "minimum", f->lo);
                cJSON_AddNumberToObject(v, "maximum", f->hi);
            }
        }
    }
    cJSON *array = property(p, "outputs", "array", "Custom outputs");
    cJSON_AddNumberToObject(array, "maxItems", MAX_OUTPUTS);
    cJSON *item = cJSON_AddObjectToObject(array, "items");
    cJSON_AddStringToObject(item, "type", "object");
    cJSON *props = cJSON_AddObjectToObject(item, "properties");
    cJSON_AddBoolToObject(property(props, "enabled", "boolean", "Enabled"), "default", true);
    cJSON *name = property(props, "name", "string", "Control name");
    cJSON_AddNumberToObject(name, "maxLength", 40);
    cJSON_AddStringToObject(name, "default", "Accessory");
    pins(property(props, "pin", "integer", "Output GPIO"), owners);
    cJSON *type = property(props, "type", "string", "Driver control");
    const char *labels[] = {"Toggle switch", "Momentary button", "PWM slider (0–100%)", "Position servo (0–180°)"};
    cJSON *options = cJSON_AddArrayToObject(type, "oneOf");
    for (int i = 0; i < OUTPUT_TYPE_COUNT; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddItemToArray(options, o);
        cJSON_AddStringToObject(o, "const", kinds[i]);
        cJSON_AddStringToObject(o, "title", labels[i]);
    }
    return root;
}
const char *accessory_parse(accessory_config *c, const cJSON *doc)
{
    for (int i = 0; i < 3; i++) {
        const cJSON *obj = get(doc, keys[i]);
        accessory_role *r = i == 0 ? &c->headlight : i == 1 ? &c->laser : &c->tilt;
        for (size_t j = 0; j < NF; j++) {
            const field *f = &fields[j];
            if (!(f->mask & (1 << i)))
                continue;
            const cJSON *v = get(obj, f->key);
            if (j && !r->enabled && !v)
                continue;
            char *p = (char *)r + f->offset;
            if (f->boolean) {
                if (!cJSON_IsBool(v))
                    return f->title;
                *(bool *)p = cJSON_IsTrue(v);
            } else {
                if (!integer(v, f->lo, f->hi))
                    return f->title;
                *(int *)p = v->valueint;
            }
        }
    }
    const cJSON *arr = get(doc, "outputs");
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) > MAX_OUTPUTS)
        return "Invalid custom output list";
    c->count = cJSON_GetArraySize(arr);
    for (int i = 0; i < c->count; i++) {
        const cJSON *obj = cJSON_GetArrayItem(arr, i);
        custom_output *o = &c->outputs[i];
        const cJSON *active = get(obj, "enabled");
        if (active && !cJSON_IsBool(active))
            return "Invalid enabled switch";
        o->enabled = !active || cJSON_IsTrue(active);
        const char *name = cJSON_GetStringValue(get(obj, "name")),
                   *type = cJSON_GetStringValue(get(obj, "type"));
        if (!name || !*name || strlen(name) >= sizeof(o->name) || !integer(get(obj, "pin"), 0, 54) || !type)
            return "Each output needs a name, GPIO and control type";
        for (o->type = 0; o->type < OUTPUT_TYPE_COUNT; o->type++)
            if (!strcmp(kinds[o->type], type))
                break;
        if (o->type == OUTPUT_TYPE_COUNT)
            return "Unknown output type";
        strcpy(o->name, name);
        o->pin = get(obj, "pin")->valueint;
    }
    return NULL;
}
const char *accessory_set(accessory_config *c, const char *path, const char *value)
{
    cJSON *doc = accessory_document(c);
    cJSON *parent = doc, *replacement = NULL;
    const char *key = path;
    const char *dot = strchr(path, '.');
    if (dot) {
        parent=NULL;
        for (int i = 0; i < 3; i++)
            if ((size_t)(dot - path) == strlen(keys[i]) && !strncmp(path, keys[i], dot - path))
                parent = cJSON_GetObjectItem(doc, keys[i]);
        key = dot + 1;
    }
    if (!strcmp(value, "on"))
        replacement = cJSON_CreateTrue();
    else if (!strcmp(value, "off"))
        replacement = cJSON_CreateFalse();
    else
        replacement = cJSON_ParseWithOpts(value, NULL, true);
    accessory_config draft = *c;
    const char *err = "Use a role field or an outputs JSON array";
    if (parent && replacement && cJSON_ReplaceItemInObjectCaseSensitive(parent, key, replacement)) {
        err = accessory_parse(&draft, doc);
        if (!err)
            *c = draft;
    } else
        cJSON_Delete(replacement);
    cJSON_Delete(doc);
    return err;
}
