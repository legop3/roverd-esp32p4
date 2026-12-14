#include "host_stats.h"
#include <math.h>
#include <sys/time.h>
#include "driver/temperature_sensor.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/idf_additions.h"

static temperature_sensor_handle_t temperature;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static uint64_t bytes[2], packets[2], previous_bytes[2];
static uint32_t previous_idle[configNUMBER_OF_CORES];
static int64_t previous_time;
static bool traffic_enabled;

static void traffic(void *station, esp_event_base_t base, int32_t event, void *data)
{
    const ip_event_tx_rx_t *sample = data;
    if (sample->esp_netif != station) return;
    int direction = sample->dir == ESP_NETIF_RX ? 0 : 1;
    portENTER_CRITICAL(&mux);
    bytes[direction] += sample->len;
    packets[direction]++;
    portEXIT_CRITICAL(&mux);
}

void host_stats_init(esp_netif_t *station)
{
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
    if (temperature_sensor_install(&cfg, &temperature) == ESP_OK &&
        temperature_sensor_enable(temperature) != ESP_OK) {
        temperature_sensor_uninstall(temperature);
        temperature = NULL;
    }
    traffic_enabled = esp_event_handler_register(IP_EVENT, IP_EVENT_TX_RX, traffic, station) == ESP_OK &&
                      esp_netif_tx_rx_event_enable(station) == ESP_OK;
}

void host_stats_reset_interval(void) { previous_time = 0; }

cJSON *host_stats_sample(void)
{
    int64_t now = esp_timer_get_time(), elapsed = now - previous_time;
    bool interval = previous_time && elapsed > 0 && elapsed < 30000000;
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "hostStats");
    struct timeval tv;
    gettimeofday(&tv, NULL);
    if (tv.tv_sec > 1600000000) cJSON_AddNumberToObject(msg, "ts", tv.tv_sec * 1000.0 + tv.tv_usec / 1000);
    cJSON *s = cJSON_AddObjectToObject(msg, "stats");
    cJSON_AddNumberToObject(s, "uptimeSec", now / 1000000);
    float temp;
    if (temperature && temperature_sensor_get_celsius(temperature, &temp) == ESP_OK)
        cJSON_AddNumberToObject(s, "cpuTempC", temp);
    size_t total = heap_caps_get_total_size(MALLOC_CAP_8BIT), available = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    cJSON_AddNumberToObject(s, "memoryTotalKb", total / 1024);
    cJSON_AddNumberToObject(s, "memoryAvailableKb", available / 1024);
    cJSON_AddNumberToObject(s, "memoryUsedPct", 100.0 * (total - available) / total);
    uint64_t idle = 0;
    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        uint32_t ticks = ulTaskGetIdleRunTimeCounterForCore(core);
        idle += (uint32_t)(ticks - previous_idle[core]);
        previous_idle[core] = ticks;
    }
    if (interval)
        cJSON_AddNumberToObject(s, "cpuUsedPct", fmax(0, 100.0 - 100.0 * idle / (elapsed * configNUMBER_OF_CORES)));
    cJSON *w = cJSON_AddObjectToObject(s, "wifi");
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddStringToObject(w, "ssidSample", (char *)ap.ssid);
        cJSON_AddNumberToObject(w, "signalDbm", ap.rssi);
        if (ap.primary >= 1 && ap.primary <= 14)
            cJSON_AddNumberToObject(w, "frequencyMhz", ap.primary == 14 ? 2484 : 2407 + 5 * ap.primary);
        else if (ap.primary >= 36 && ap.primary <= 177)
            cJSON_AddNumberToObject(w, "frequencyMhz", 5000 + 5 * ap.primary);
    }
    if (traffic_enabled) {
        uint64_t b[2], p[2];
        portENTER_CRITICAL(&mux);
        for (int i = 0; i < 2; i++) { b[i] = bytes[i]; p[i] = packets[i]; }
        portEXIT_CRITICAL(&mux);
        for (int i = 0; i < 2; i++) {
            cJSON_AddNumberToObject(w, i ? "txBytes" : "rxBytes", b[i]);
            cJSON_AddNumberToObject(w, i ? "txPackets" : "rxPackets", p[i]);
            if (interval) cJSON_AddNumberToObject(w, i ? "uploadMbps" : "downloadMbps",
                                                   (b[i] - previous_bytes[i]) * 8.0 / elapsed);
            previous_bytes[i] = b[i];
        }
    }
    previous_time = now;
    return msg;
}
