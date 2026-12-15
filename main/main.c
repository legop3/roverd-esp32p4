#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "protocol.h"
#include "camera.h"
#include "chassis.h"
#include "audio.h"
#include "settings.h"
#include "host_stats.h"
#include "esp_system.h"
#include "rtsp_publish.h"

typedef struct {
    rover_channel channel;
    esp_websocket_client_handle_t ws;
    char input[8192];
    size_t used;
    bool receiving;
} connection;

static connection control, management;
static char video_url[384], mic_url[400], speaker_url[400];
static bool audio_ready;
static i2c_master_bus_handle_t board_bus;
static const char *TAG = "roverd";

static void send_json(connection *c, cJSON *message)
{
    if (!message) return;
    char *wire = cJSON_PrintUnformatted(message);
    cJSON_Delete(message);
    if (wire) {
        size_t len = strlen(wire);
        if (esp_websocket_client_send_text(c->ws, wire, len, pdMS_TO_TICKS(2000)) != len)
            ESP_LOGW(TAG, "WebSocket write failed");
        cJSON_free(wire);
    }
}

static void on_socket(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    connection *c = arg;
    esp_websocket_event_data_t *frame = data;
    if (event == WEBSOCKET_EVENT_CONNECTED) {
        c->receiving = false;
        ESP_LOGI(TAG, "%s connected as %s", c->channel.management ? "Management" : "Control", c->channel.name);
        send_json(c, rover_hello(&c->channel));
        if (!c->channel.management) {
            send_json(c, rover_state(&c->channel));
            rover_audio_cue(CUE_READY);
        }
    } else if (event == WEBSOCKET_EVENT_DISCONNECTED) {
        c->receiving = false;
        ESP_LOGW(TAG, "%s disconnected", c->channel.management ? "Management" : "Control");
        if (!c->channel.management) chassis_stop();
        if (!c->channel.management) accessories_disconnect();
    } else if (event == WEBSOCKET_EVENT_DATA) {
        if (frame->op_code == 1 && frame->payload_offset == 0) {
            c->used = 0;
            c->receiving = true;
        } else if (frame->op_code > 1) {
            if (frame->op_code == 2) c->receiving = false;
            return;
        }
        if (!c->receiving) return;
        if ((size_t)frame->data_len >= sizeof(c->input) - c->used) {
            c->receiving = false;
            return;
        }
        if (frame->data_len) memcpy(c->input + c->used, frame->data_ptr, frame->data_len);
        c->used += frame->data_len;
        if (frame->fin && frame->payload_offset + frame->data_len == frame->payload_len) {
            c->receiving = false;
            c->input[c->used] = 0;
            cJSON *request = cJSON_ParseWithOpts(c->input, NULL, true);
            cJSON *ack = rover_command(&c->channel, request);
            const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "type"));
            bool changed = type && (!strcmp(type,"speaker")||!strcmp(type,"laser")||!strcmp(type,"headlight")) && ack &&
                strcmp(cJSON_GetObjectItemCaseSensitive(ack, "status")->valuestring, "ok") == 0;
            bool restart = type && strcmp(type, "config.set") == 0 && ack && c->channel.management &&
                strcmp(cJSON_GetObjectItemCaseSensitive(ack, "status")->valuestring, "ok") == 0;
            send_json(c, ack);
            if (restart) {
                vTaskDelay(pdMS_TO_TICKS(200));
                esp_restart();
            }
            if (changed) send_json(c, rover_state(&c->channel));
            cJSON_Delete(request);
        }
    }
}

static void start_socket(connection *c, bool mgmt)
{
    c->channel.chassis_hello = chassis_hello;
    c->channel.chassis_command = chassis_command;
    c->channel.chassis_state = chassis_state;
    c->channel.name = rover.name;
    c->channel.private_rover = rover.private_rover;
    c->channel.management = mgmt;
    c->channel.description = rover.description;
    c->channel.color = rover.color;
    c->channel.config = settings_public;
    c->channel.schema = settings_schema;
    c->channel.save_config = settings_save_management;
    if (audio_ready) {
        c->channel.mic_url = rover.mic ? mic_url : NULL;
        c->channel.speaker_url = rover.speaker ? speaker_url : NULL;
        c->channel.audio_status = rover_audio_status;
        c->channel.speaker_get = rover.speaker ? rover_speaker_get : NULL;
        c->channel.speaker_set = rover.speaker ? rover_speaker_set : NULL;
    }
    c->channel.video_status = rover_camera_status;
    c->channel.video_url = rover.video && video_url[0] ? video_url : NULL;
    c->channel.accessories_hello=accessories_hello;
    c->channel.accessories_state=accessories_state;
    c->channel.accessories_command=accessories_command;
    esp_websocket_client_config_t config = {
        .host = rover.host, .port = 65037,
        .transport = WEBSOCKET_TRANSPORT_OVER_TCP,
        .path = mgmt ? "/rover/management" : "/rover",
        .task_stack = 12288, .network_timeout_ms = 5000, .reconnect_timeout_ms = 3000,
    };
    c->ws = esp_websocket_client_init(&config);
    ESP_ERROR_CHECK(c->ws ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_websocket_register_events(c->ws, WEBSOCKET_EVENT_ANY, on_socket, c));
    ESP_ERROR_CHECK(esp_websocket_client_start(c->ws));
}

static void publish_host_stats(void *arg)
{
    for (;;) {
        if (esp_websocket_client_is_connected(management.ws))
            send_json(&management, host_stats_sample());
        else
            host_stats_reset_interval();
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

static void publish_chassis(void *arg)
{
    cJSON *previous = NULL;
    for (;;) {
        if (esp_websocket_client_is_connected(control.ws)) {
            cJSON *snapshot = rover_state(&control.channel);
            if (!cJSON_Compare(snapshot,previous,true)) {
                send_json(&control,cJSON_Duplicate(snapshot,true));
                cJSON_Delete(previous);
                previous = snapshot;
            } else cJSON_Delete(snapshot);
            send_json(&control,chassis_result());
            send_json(&control,chassis_sensor());
        } else { cJSON_Delete(previous); previous = NULL; }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    static bool wifi_announced;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        accessories_disconnect();
        wifi_announced=false;
        chassis_stop();
    }
    if (base == IP_EVENT && !wifi_announced) {
        wifi_announced=true;
        rover_audio_cue(CUE_WIFI);
    }
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED))
        esp_wifi_connect();
    if (base == IP_EVENT && !control.ws) {
        rtsp_publish_url(video_url, sizeof(video_url), rover.host, rover.name);
        snprintf(mic_url, sizeof(mic_url), "%s-audio", video_url);
        snprintf(speaker_url, sizeof(speaker_url), "%s-speaker", video_url);
        start_socket(&control, false);
        start_socket(&management, true);
        xTaskCreate(publish_host_stats,"hostStats",6144,NULL,2,NULL);
        esp_sntp_config_t clock = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        esp_netif_sntp_init(&clock);
        if (rover.chassis.mode != BASE_NONE) {
            xTaskCreate(publish_chassis,"telemetry",6144,NULL,3,NULL);
        }
        if (rover.video) xTaskCreate(rover_camera_task, "camera", 12288, board_bus, 4, NULL);
        if (audio_ready) rover_audio_start(speaker_url);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    settings_init();
    accessories_init();
    chassis_init();
    settings_console_start();
    i2c_master_bus_config_t bus = {.i2c_port = I2C_NUM_0, .sda_io_num = 7, .scl_io_num = 8,
                                   .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                   .flags.enable_internal_pullup = true};
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &board_bus));
    audio_ready = (rover.mic || rover.speaker) && rover_audio_init(board_bus);
    if ((rover.mic || rover.speaker) && !audio_ready) ESP_LOGW(TAG, "ES8311 audio unavailable");
    if (audio_ready) rover_audio_cue(CUE_BOOT);
    if (!strlen(rover.host) || !strlen(rover.ssid) || !strlen(rover.name)) {
        ESP_LOGI(TAG, "Configure Wi-Fi and server over USB; type help");
        return;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    host_stats_init(esp_netif_create_default_wifi_sta());
    ESP_ERROR_CHECK(esp_hosted_init());
    ESP_ERROR_CHECK(esp_hosted_connect_to_slave());
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    wifi_config_t wifi = {0};
    memcpy(wifi.sta.ssid, rover.ssid, strlen(rover.ssid));
    memcpy(wifi.sta.password, rover.password, strlen(rover.password));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
}
