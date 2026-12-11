#include "settings.h"
#include "chassis.h"
#include <stddef.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"

rover_settings rover = {
    .chassis = CHASSIS_DEFAULTS, .name = CONFIG_ROVER_NAME, .host = CONFIG_ROVER_HOST, .ssid = CONFIG_ROVER_SSID,
    .password = CONFIG_ROVER_PASSWORD, .color = "#5588cc", .video = true, .mic = true, .speaker = true,
#ifdef CONFIG_ROVER_OUTPUT
    .output = true,
#endif
};
static SemaphoreHandle_t lock;
static bool restarting;
static const char *categories[] = {"video", "audioCapture", "audioPlayback"};

void settings_init(void)
{
    lock = xSemaphoreCreateMutex();
    assert(lock);
    nvs_handle_t nv;
    esp_err_t err = nvs_open("rover-config", NVS_READONLY, &nv);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    ESP_ERROR_CHECK(err);
    rover_settings saved = rover;
    size_t size = sizeof(saved);
    err = nvs_get_blob(nv, "settings-v1", &saved, &size);
    if (err == ESP_OK && size == offsetof(rover_settings,chassis)) saved.chassis = (chassis_config)CHASSIS_DEFAULTS;
    nvs_close(nv);
    if (err == ESP_OK && (size == sizeof(saved) || size == offsetof(rover_settings,chassis))) rover = saved;
    else ESP_LOGW("settings", "Using build defaults; could not load saved configuration");
}

static const char *save(const rover_settings *value)
{
    if (!value->name[0] || !value->host[0] || !value->ssid[0]) return "Name, server and Wi-Fi SSID are required";
    const char *invalid = chassis_validate(&value->chassis,value->output);
    if (invalid) return invalid;
    xSemaphoreTake(lock, portMAX_DELAY);
    const char *error = NULL;
    if (restarting) error = "A configuration save is already restarting the rover";
    else if (!chassis_pause()) error = "Undocking in progress";
    else {
        nvs_handle_t nv;
        esp_err_t err = nvs_open("rover-config", NVS_READWRITE, &nv);
        if (err == ESP_OK) {
            err = nvs_set_blob(nv, "settings-v1", value, sizeof(*value));
            if (err == ESP_OK) err = nvs_commit(nv);
            nvs_close(nv);
        }
        if (err == ESP_OK) restarting = true;
        else { chassis_resume(); error = "Could not commit configuration to flash"; }
    }
    xSemaphoreGive(lock);
    return error;
}

static cJSON *document(const rover_settings *s)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *identity = cJSON_AddObjectToObject(root,"identity");
    cJSON_AddStringToObject(identity, "name", s->name);
    cJSON_AddStringToObject(identity, "description", s->description);
    cJSON_AddStringToObject(identity, "color", s->color);
    char url[160];
    snprintf(url, sizeof(url), "ws://%s:65037/rover", s->host);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(root,"connection"), "serverUrl", url);
    cJSON *accessories = cJSON_AddObjectToObject(root,"accessories");
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(accessories,"gpio2"),"enabled",s->output);
    cJSON_AddItemToObject(root,"chassis",chassis_document(&s->chassis,false));
    cJSON *media = cJSON_AddObjectToObject(root, "media");
    bool enabled[] = {s->video, s->mic, s->speaker};
    for (unsigned i = 0; i < 3; i++)
        cJSON_AddBoolToObject(cJSON_AddObjectToObject(media, categories[i]), "enabled", enabled[i]);
    return root;
}

cJSON *settings_public(void) { return document(&rover); }

static cJSON *object_schema(cJSON *schema)
{
    cJSON_AddStringToObject(schema, "type", "object");
    cJSON_AddBoolToObject(schema, "additionalProperties", false);
    return cJSON_AddObjectToObject(schema, "properties");
}

static cJSON *section(cJSON *properties,const char *key,const char *title)
{
    cJSON *schema = cJSON_AddObjectToObject(properties,key);
    cJSON_AddStringToObject(schema,"title",title);
    return object_schema(schema);
}

static void field(cJSON *props, const char *key, const char *type, const char *title, int max)
{
    cJSON *f = cJSON_AddObjectToObject(props, key);
    cJSON_AddStringToObject(f, "type", type);
    cJSON_AddStringToObject(f, "title", title);
    if (max) cJSON_AddNumberToObject(f, "maxLength", max);
}

cJSON *settings_schema(void)
{
    cJSON *root = cJSON_CreateObject(), *p = object_schema(root);
    cJSON *identity = section(p,"identity","Rover identity");
    field(identity,"name","string","Rover name",64);
    field(identity,"description","string","Description",160);
    field(identity,"color","string","Roster color (#RRGGBB)",7);
    field(section(p,"connection","Server connection"),"serverUrl","string","Control WebSocket URL",159);
    cJSON_AddItemToObject(p,"chassis",chassis_document(NULL,true));
    cJSON *accessories = section(p,"accessories","Accessories");
    field(section(accessories,"gpio2","GPIO2 accessory output"),"enabled","boolean","Enable output",0);
    cJSON *media = section(p,"media","Camera and audio");
    const char *titles[] = {"OV5647 camera", "Onboard microphone", "Speaker output"};
    for (unsigned i = 0; i < 3; i++)
        field(section(media,categories[i],titles[i]), "enabled", "boolean", "Enabled", 0);
    return root;
}

static const char *set(rover_settings *s, const char *key, const char *v)
{
    if (!strncmp(key,"identity.",9)) key += 9;
    if (!strcmp(key,"accessories.gpio2.enabled")) key="gpio2";
    if (!strncmp(key,"chassis.",8)) return chassis_set(&s->chassis,key+8,v);
    size_t n = strlen(v);
    for (size_t i = 0; i < n; i++) if ((unsigned char)v[i] < 32 || v[i] == 127) return "Control characters are invalid";
    if (!strcmp(key,"name") && n && n < sizeof(s->name)) {
        if (!strcmp(v,".") || !strcmp(v,"..") || !strcmp(v," ")) return "Invalid name";
        strcpy(s->name,v);
    } else if (!strcmp(key,"description") && n < sizeof(s->description)) strcpy(s->description,v);
    else if (!strcmp(key,"color") && n == 7 && v[0] == '#' && strspn(v+1,"abcdefABCDEF0123456789") == 6) strcpy(s->color,v);
    else if (!strcmp(key,"ssid") && n && n < sizeof(s->ssid)) strcpy(s->ssid,v);
    else if (!strcmp(key,"password") && (!n || (n >= 8 && n <= 63) ||
        (n == 64 && strspn(v,"abcdefABCDEF0123456789") == 64))) strcpy(s->password,v);
    else if (!strcmp(key,"server") && n && n < sizeof(s->host)) {
        for (size_t i = 0; i < n; i++)
            if (!isalnum((unsigned char)v[i]) && v[i] != '.' && v[i] != '-') return "Use a hostname or IPv4 address";
        strcpy(s->host,v);
    } else {
        bool *b = !strcmp(key,"camera") ? &s->video : !strcmp(key,"mic") ? &s->mic :
                  !strcmp(key,"speaker") ? &s->speaker : !strcmp(key,"gpio2") ? &s->output : NULL;
        if (!b) return "Unknown field or invalid value";
        if (!strcmp(v,"on")) *b = true;
        else if (!strcmp(v,"off")) *b = false;
        else return "Use on or off";
    }
    return NULL;
}

static const cJSON *item(const cJSON *o, const char *key) { return cJSON_GetObjectItemCaseSensitive(o,key); }

const char *settings_save_management(const cJSON *doc)
{
    rover_settings s = rover;
    bool legacy = item(doc,"identity")==NULL;
    const cJSON *identity = legacy ? doc : item(doc,"identity");
    const cJSON *connection = legacy ? doc : item(doc,"connection");
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != (legacy?7:5)) return "Expected complete rover configuration";
    const char *keys[] = {"name","description","color"};
    for (unsigned i = 0; i < 3; i++) {
        const char *v = cJSON_GetStringValue(item(identity,keys[i]));
        if (!v || set(&s,keys[i],v)) return keys[i];
    }
    const char *url = cJSON_GetStringValue(item(connection,"serverUrl"));
    const char *suffix = ":65037/rover";
    if (!url || strncmp(url,"ws://",5)) return "Expected ws://host:65037/rover";
    const char *end = strchr(url+5, ':');
    if (!end || strcmp(end,suffix) || end-url-5 >= sizeof(s.host)) return "Expected ws://host:65037/rover";
    char host[sizeof(s.host)] = {0};
    memcpy(host,url+5,end-url-5);
    if (set(&s,"server",host)) return "Invalid server hostname";
    const cJSON *output = legacy ? item(doc,"gpio2Output") : item(item(item(doc,"accessories"),"gpio2"),"enabled");
    if (!cJSON_IsBool(output)) return "Expected GPIO2 enabled switch";
    s.output = cJSON_IsTrue(output);
    const cJSON *media = item(doc,"media");
    if (!cJSON_IsObject(media) || cJSON_GetArraySize(media) != 3) return "Expected complete media configuration";
    bool *flags[] = {&s.video,&s.mic,&s.speaker};
    for (unsigned i=0; i<3; i++) {
        const cJSON *group = item(media,categories[i]);
        const cJSON *enabled = item(group,"enabled");
        if (!cJSON_IsObject(group) || cJSON_GetArraySize(group)!=1 || !cJSON_IsBool(enabled)) return "Expected media enabled boolean";
        *flags[i] = cJSON_IsTrue(enabled);
    }
    const char *invalid = chassis_parse(&s.chassis,item(doc,"chassis"));
    return invalid ? invalid : save(&s);
}

static void output(const char *text) { uart_write_bytes(UART_NUM_0,text,strlen(text)); }

static void console(void *arg)
{
    rover_settings draft = rover;
    char line[256];
    size_t len = 0;
    bool hidden = false, overflow = false, cr = false;
    output("\r\nRover setup. Type help.\r\nrover> ");
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0,&ch,1,portMAX_DELAY) != 1) continue;
        if (ch == '\n' && cr) { cr = false; continue; }
        cr = ch == '\r';
        if (!cr && ch != '\n') {
            if (ch == 3) { hidden = overflow = false; len = 0; output("\r\nrover> "); }
            else if (ch == 8 || ch == 127) { if (len && !overflow) { len--; if (!hidden) output("\b \b"); } }
            else if (ch >= 32 && !overflow) {
                if (len+1 >= sizeof(line)) overflow = true;
                else { line[len++] = ch; if (!hidden) uart_write_bytes(UART_NUM_0,&ch,1); }
            }
            continue;
        }
        output("\r\n"); line[len] = 0;
        const char *error = NULL;
        if (overflow) { error = "Line too long"; hidden = false; }
        else if (hidden) { error = set(&draft,"password",line); hidden = false; if (!error) output("Password staged.\r\n"); }
        else if (!strcmp(line,"help")) output("show | set FIELD VALUE | password | discard | save | help\r\nFields: name description color server ssid camera mic speaker gpio2 chassis.FIELD (see show)\r\nMedia and gpio2 take on/off. save writes flash and reboots. Ctrl-C cancels input.\r\n");
        else if (!strcmp(line,"show")) {
            cJSON *doc = document(&draft);
            cJSON_AddStringToObject(doc,"ssid",draft.ssid);
            char *json = cJSON_Print(doc);
            if (json) { output(json); cJSON_free(json); }
            cJSON_Delete(doc); output("\r\n");
        } else if (!strcmp(line,"password")) { hidden = true; output("Wi-Fi password (hidden): "); }
        else if (!strcmp(line,"discard")) { draft = rover; output("Draft reset.\r\n"); }
        else if (!strncmp(line,"set ",4)) {
            char *key = line+4, *v = strchr(key,' ');
            if (!v || !strncmp(key,"password ",9)) error = "Use set FIELD VALUE or the password command";
            else { *v++ = 0; error = set(&draft,key,v); if (!error) output("Staged.\r\n"); }
        } else if (!strcmp(line,"save")) {
            error = save(&draft);
            if (!error) {
                output("Saved. Restarting.\r\n");
                uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(250));
                esp_restart();
            }
        } else if (*line) error = "Unknown command. Type help";
        memset(line,0,sizeof(line)); len = 0; overflow = false;
        if (error) { output("Error: "); output(error); output("\r\n"); }
        if (!hidden) output("rover> ");
    }
}

void settings_console_start(void)
{
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
    if (xTaskCreate(console,"setup",6144,NULL,3,NULL) != pdPASS) abort();
}
