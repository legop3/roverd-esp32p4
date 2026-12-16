#include "settings.h"
#include "serial_menu.h"
#include "chassis.h"
#include <stddef.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"

rover_settings rover = {
    .camera_fps=30, .camera_kbps=1400, .mic_gain_db=24, .mic_kbps=40,
    .chassis = CHASSIS_DEFAULTS, .name = CONFIG_ROVER_NAME, .host = CONFIG_ROVER_HOST, .ssid = CONFIG_ROVER_SSID,
    .password = CONFIG_ROVER_PASSWORD, .color = "#5588cc", .video = true, .mic = true, .speaker = true,
    .accessories=ACCESSORY_DEFAULTS, .saturation=75, .contrast=100, .exposure_target=80,
};
static SemaphoreHandle_t lock;
static bool restarting;
static const char *categories[] = {"video", "audioCapture", "audioPlayback"};

// Choices shared by the USB and management menus.
typedef struct {
    unsigned category;
    const char *key, *title;
    size_t offset;
    int values[9];
    size_t count;
} media_option;
static const media_option media_options[] = {
    {0,"fps","Frame rate (fps)",offsetof(rover_settings,camera_fps),{10,15,20,30},4},
    {0,"bitrate","H.264 target bitrate (kb/s)",offsetof(rover_settings,camera_kbps),{400,800,1400,2000,3000},5},
    {0,"rotation","Camera rotation (degrees)",offsetof(rover_settings,rotation),{0,180},2},
    {0,"saturation","Color saturation (% of stock)",offsetof(rover_settings,saturation),{0,25,50,65,75,85,100,115,130},9},
    {0,"contrast","Contrast (% of stock)",offsetof(rover_settings,contrast),{60,75,90,100,110,125,140},7},
    {0,"exposureTarget","Auto-exposure target (higher is brighter)",offsetof(rover_settings,exposure_target),{32,40,50,64,80,96,112,128,160},9},
    {1,"gain","Microphone gain (dB)",offsetof(rover_settings,mic_gain_db),{0,6,12,18,24,30,36,42},8},
    {1,"bitrate","Opus target bitrate (kb/s)",offsetof(rover_settings,mic_kbps),{32,40,64,96},4},
};
#define MEDIA_COUNT (sizeof(media_options)/sizeof(media_options[0]))

static const char *set_media(rover_settings *s,const media_option *o,long value)
{
    for(size_t i=0;i<o->count;i++){
        if(value==o->values[i]){
            *(int*)((char*)s+o->offset)=value;
            return NULL;
        }
    }
    return o->title;
}

void settings_init(void)
{
    lock = xSemaphoreCreateMutex();
    assert(lock);
    nvs_handle_t nv;
    esp_err_t err = nvs_open("rover-config", NVS_READONLY, &nv);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    ESP_ERROR_CHECK(err);
    rover_settings *saved=malloc(sizeof(*saved));
    if(!saved){nvs_close(nv);abort();}
    *saved=rover;
    size_t size=sizeof(*saved);
    err=nvs_get_blob(nv,"settings-v4",saved,&size);
    const size_t previous_size = offsetof(rover_settings, private_rover);
    bool valid=err==ESP_OK && (size==sizeof(*saved) || size==previous_size);
    if(err==ESP_ERR_NVS_NOT_FOUND){
        size=sizeof(*saved);
        err=nvs_get_blob(nv,"settings-v3",saved,&size);
        valid=err==ESP_OK && size==previous_size-sizeof(int);
        if(valid){
            unsigned char *bytes=(unsigned char*)saved;
            size_t split=offsetof(rover_settings,chassis)+offsetof(chassis_config,capacityMah);
            memmove(bytes+split+sizeof(int),bytes+split,size-split);
            saved->chassis.capacityMah=0;
        }
    }
    if(err==ESP_ERR_NVS_NOT_FOUND){
        const size_t split=offsetof(rover_settings,chassis)+offsetof(chassis_config,voltageMonitor);
        const size_t delta=offsetof(rover_settings,camera_fps)-split;
        size=sizeof(*saved);
        err=nvs_get_blob(nv,"settings-v2",saved,&size);
        valid=err==ESP_OK && (size==previous_size-delta ||
            size==offsetof(rover_settings,saturation)-delta || size==offsetof(rover_settings,accessories)-delta);
        if(valid){
            unsigned char *bytes=(unsigned char*)saved;
            memmove(bytes+split+delta,bytes+split,size-split);
            saved->chassis.voltageMonitor=0;
            saved->chassis.capacityMah=0;
            memcpy(bytes+size+delta,(const char*)&rover+size+delta,sizeof(*saved)-size-delta);
        }
    }
    if(err==ESP_ERR_NVS_NOT_FOUND){
        const size_t identity=offsetof(rover_settings,chassis);
        const size_t old_end=identity+offsetof(chassis_config,driver);
        const size_t media_bytes=offsetof(rover_settings,accessories)-offsetof(rover_settings,camera_fps);
        size=sizeof(*saved);
        err=nvs_get_blob(nv,"settings-v1",saved,&size);
        valid=err==ESP_OK && (size==identity || size==old_end || size==old_end+media_bytes);
        if(valid && size>old_end){
            unsigned char *bytes=(unsigned char*)saved;
            memmove(&saved->camera_fps,bytes+old_end,media_bytes);
            memcpy(bytes+old_end,(const unsigned char*)&rover+old_end,offsetof(rover_settings,camera_fps)-old_end);
        }
    }
    nvs_close(nv);
    if(valid) rover=*saved;
    else ESP_LOGW("settings","Using build defaults; could not load saved configuration");
    free(saved);
}

static const char *save(const rover_settings *value)
{
    if (!value->name[0] || !value->host[0] || !value->ssid[0]) return "Name, server and Wi-Fi SSID are required";
    const char *invalid = chassis_validate(&value->chassis);
    if(!invalid) invalid=accessory_validate(&value->accessories,&value->chassis);
    if (invalid) return invalid;
    xSemaphoreTake(lock, portMAX_DELAY);
    const char *error = NULL;
    if (restarting) error = "A configuration save is already restarting the rover";
    else if (!chassis_pause()) error = "Undocking in progress";
    else {
        nvs_handle_t nv;
        esp_err_t err = nvs_open("rover-config", NVS_READWRITE, &nv);
        if (err == ESP_OK) {
            err = nvs_set_blob(nv, "settings-v4", value, sizeof(*value));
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
    cJSON_AddBoolToObject(identity, "private", s->private_rover);
    char url[160];
    snprintf(url, sizeof(url), "ws://%s:65037/rover", s->host);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(root,"connection"), "serverUrl", url);
    cJSON_AddItemToObject(root,"accessories",accessory_document(&s->accessories));
    cJSON_AddItemToObject(root,"chassis",chassis_document(&s->chassis,false));
    cJSON *media = cJSON_AddObjectToObject(root, "media");
    bool enabled[] = {s->video, s->mic, s->speaker};
    for (unsigned i = 0; i < 3; i++)
        cJSON_AddBoolToObject(cJSON_AddObjectToObject(media, categories[i]), "enabled", enabled[i]);
    for(size_t i=0;i<MEDIA_COUNT;i++){
        const media_option *o=&media_options[i];
        cJSON *group=cJSON_GetObjectItemCaseSensitive(media,categories[o->category]);
        cJSON_AddNumberToObject(group,o->key,*(const int*)((const char*)s+o->offset));
    }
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
    field(identity,"private","boolean","Private rover",0);
    field(section(p,"connection","Server connection"),"serverUrl","string","Control WebSocket URL",159);
    cJSON_AddItemToObject(p,"chassis",chassis_document(NULL,true));
    cJSON_AddItemToObject(p,"accessories",accessory_schema(&rover.accessories,&rover.chassis));
    cJSON *media = section(p,"media","Camera and audio");
    const char *titles[] = {"OV5647 camera", "Onboard microphone", "Speaker output"};
    for (unsigned i=0;i<3;i++){
        cJSON *props=section(media,categories[i],titles[i]);
        field(props,"enabled","boolean","Enabled",0);
        if(i==2) continue;
        cJSON *group=cJSON_GetObjectItemCaseSensitive(media,categories[i]);
        // Hidden values are retained in the management draft when a stream is disabled.
        cJSON_DeleteItemFromObject(group,"additionalProperties");
        cJSON *condition=cJSON_AddObjectToObject(group,"if");
        cJSON *enabled=cJSON_AddObjectToObject(cJSON_AddObjectToObject(condition,"properties"),"enabled");
        cJSON_AddBoolToObject(enabled,"const",true);
        props=cJSON_AddObjectToObject(cJSON_AddObjectToObject(group,"then"),"properties");
        for(size_t j=0;j<MEDIA_COUNT;j++){
            const media_option *o=&media_options[j];
            if(o->category!=i)continue;
            cJSON *opt=cJSON_AddObjectToObject(props,o->key);
            cJSON_AddStringToObject(opt,"type","integer");
            cJSON_AddStringToObject(opt,"title",o->title);
            cJSON_AddItemToObject(opt,"enum",cJSON_CreateIntArray(o->values,o->count));
        }
    }
    return root;
}

static const char *set_text(rover_settings *s, const char *key, const char *v)
{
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
    } else return "Invalid setting";
    return NULL;
}

static const cJSON *item(const cJSON *o, const char *key) { return cJSON_GetObjectItemCaseSensitive(o,key); }

static const char *save_document(const cJSON *doc, bool usb)
{
    rover_settings s = rover;
    bool legacy = item(doc,"identity")==NULL;
    const cJSON *identity = legacy ? doc : item(doc,"identity");
    const cJSON *connection = legacy ? doc : item(doc,"connection");
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != (usb ? 6 : legacy ? 7 : 5)) return "Expected complete rover configuration";
    if (usb) {
        const cJSON *wifi = item(doc,"wifi");
        const char *ssid = cJSON_GetStringValue(item(wifi,"ssid"));
        const char *password = cJSON_GetStringValue(item(wifi,"password"));
        if (!ssid || set_text(&s,"ssid",ssid)) return "Enter a Wi-Fi network name (1–32 bytes)";
        if (!password || set_text(&s,"password",password)) return "Invalid Wi-Fi password length";
    }
    const cJSON *privacy = item(identity,"private");
    if (!legacy && privacy) {
        if (!cJSON_IsBool(privacy)) return "Private rover must be on or off";
        s.private_rover = cJSON_IsTrue(privacy);
    }
    const char *keys[] = {"name","description","color"};
    for (unsigned i = 0; i < 3; i++) {
        const char *v = cJSON_GetStringValue(item(identity,keys[i]));
        if (!v || set_text(&s,keys[i],v)) return keys[i];
    }
    const char *url = cJSON_GetStringValue(item(connection,"serverUrl"));
    const char *suffix = ":65037/rover";
    if (!url || strncmp(url,"ws://",5)) return "Expected ws://host:65037/rover";
    const char *end = strchr(url+5, ':');
    if (!end || strcmp(end,suffix) || end-url-5 >= sizeof(s.host)) return "Expected ws://host:65037/rover";
    char host[sizeof(s.host)] = {0};
    memcpy(host,url+5,end-url-5);
    if (set_text(&s,"server",host)) return "Invalid server hostname";
    const char *role_error=accessory_parse(&s.accessories,item(doc,"accessories"));
    if(role_error)return role_error;
    const cJSON *media = item(doc,"media");
    if (!cJSON_IsObject(media) || cJSON_GetArraySize(media) != 3) return "Expected complete media configuration";
    bool *flags[] = {&s.video,&s.mic,&s.speaker};
    for (unsigned i=0; i<3; i++) {
        const cJSON *group = item(media,categories[i]);
        const cJSON *enabled = item(group,"enabled");
        if (!cJSON_IsObject(group) || !cJSON_IsBool(enabled)) return "Expected media enabled boolean";
        *flags[i] = cJSON_IsTrue(enabled);
        const cJSON *entry;
        cJSON_ArrayForEach(entry,group){
            if(!strcmp(entry->string,"enabled"))continue;
            const media_option *option=NULL;
            for(size_t j=0;j<MEDIA_COUNT;j++)
                if(media_options[j].category==i && !strcmp(entry->string,media_options[j].key))option=&media_options[j];
            if(!option)return "Unknown media option";
            if(!cJSON_IsNumber(entry)||entry->valuedouble!=entry->valueint)return option->title;
            const char *error=set_media(&s,option,entry->valueint);
            if(error)return error;
        }
    }
    const char *invalid = chassis_parse(&s.chassis,item(doc,"chassis"));
    return invalid ? invalid : save(&s);
}

static void output(const char *text) { uart_write_bytes(UART_NUM_0,text,strlen(text)); }

const char *settings_save_management(const cJSON *doc) { return save_document(doc,false); }
static const char *menu_save(const cJSON *doc) { return save_document(doc,true); }

// Treat CRLF as one selection.
static int console_char(void)
{
    static bool cr;
    uint8_t ch;
    for (;;) {
        if (uart_read_bytes(UART_NUM_0,&ch,1,portMAX_DELAY) != 1) continue;
        bool skip = cr && ch == '\n';
        cr = ch == '\r';
        if (!skip) return ch;
    }
}

static bool menu_read(char *buf, size_t capacity, bool secret)
{
    size_t n = 0;
    bool overflow = false;
    for (;;) {
        int ch = console_char();
        if (ch == 3 || ch == '\r' || ch == '\n') {
            output("\r\n");
            buf[n] = 0;
            if (overflow) output("Entry too long.\r\n");
            return ch != 3 && !overflow;
        }
        if (ch == 8 || ch == 127) {
            if (n && !overflow) { n--; if (!secret) output("\b \b"); }
        } else if (ch >= 32 && !overflow) {
            if (n+1 >= capacity) overflow = true;
            else {
                buf[n++] = ch;
                if (!secret) uart_write_bytes(UART_NUM_0,&buf[n-1],1);
            }
        }
    }
}

static bool open_menu(const rover_settings *draft)
{
    cJSON *schema = settings_schema(), *doc = document(draft);
    cJSON *props = section(cJSON_GetObjectItem(schema,"properties"),"wifi","Wi-Fi setup");
    field(props,"ssid","string","Network name (SSID)",32);
    field(props,"password","string","Wi-Fi password",64);
    cJSON_AddBoolToObject(cJSON_GetObjectItem(props,"password"),"writeOnly",true);
    cJSON *wifi = cJSON_AddObjectToObject(doc,"wifi");
    cJSON_AddStringToObject(wifi,"ssid",draft->ssid);
    cJSON_AddStringToObject(wifi,"password",draft->password);
    const serial_menu_io io = {output,menu_read,menu_save};
    bool saved = serial_menu(schema,doc,&io);
    cJSON_Delete(doc);
    cJSON_Delete(schema);
    return saved;
}
static void restart_console(void)
{
    output("Saved. Restarting.\r\n");
    uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(250));
    esp_restart();
}

static void console(void *arg)
{
    for (;;) {
        if (open_menu(&rover)) restart_console();
        output("Unsaved edits discarded.\r\n");
    }
}

void settings_console_start(void)
{
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
    if (xTaskCreate(console,"setup",12288,NULL,3,NULL) != pdPASS) abort();
}
