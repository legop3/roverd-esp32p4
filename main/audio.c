#include "settings.h"
#include "audio.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "rtsp_publish.h"
#include <stdatomic.h>
#include <math.h>
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include <stdlib.h>
#include <string.h>

static esp_codec_dev_handle_t codec;
static _Atomic unsigned settings = 45;
static _Atomic(const char *) mic_status = "starting", playback_status = "starting";
static const char *TAG = "audio";

const char *rover_audio_status(bool playback)
{
    return playback ? atomic_load(&playback_status) : atomic_load(&mic_status);
}

speaker_settings rover_speaker_get(void)
{
    unsigned s = atomic_load(&settings);
    return (speaker_settings){.volume = s & 127, .sync1 = (s & 128) != 0, .sync2 = (s & 256) != 0};
}

bool rover_speaker_set(speaker_settings s)
{
    uint16_t value = s.volume | (s.sync1 << 7) | (s.sync2 << 8);
    if (value == atomic_load(&settings)) return true;
    if (esp_codec_dev_set_out_vol(codec, s.volume) != 0) return false;
    nvs_handle_t nv;
    esp_err_t err = nvs_open("audio", NVS_READWRITE, &nv);
    if (err == ESP_OK) {
        err = nvs_set_u16(nv, "speaker", value);
        if (err == ESP_OK) err = nvs_commit(nv);
        nvs_close(nv);
    }
    if (err != ESP_OK) {
        esp_codec_dev_set_out_vol(codec, rover_speaker_get().volume);
        return false;
    }
    atomic_store(&settings, value);
    return true;
}

// The codec has one playback clock. Mix local cues into decoded rover audio
// before its sole writer sends a block to I²S.
static QueueHandle_t cues;
static StreamBufferHandle_t decoded;
typedef struct { unsigned hz, ms; } note;
static const note melodies[][4] = {
    [CUE_BOOT] = {{392,90},{494,130}},
    [CUE_WIFI] = {{587,105}},
    [CUE_READY] = {{494,75},{587,80},{784,170}},
};
static const char *const cue_names[] = {"boot","Wi-Fi","MRR ready"};

void rover_audio_cue(rover_cue cue)
{
    if (cues && rover_speaker_get().volume) xQueueSend(cues,&cue,0);
}

static void output_audio(void *arg)
{
    int16_t block[480];
    const note *tone = NULL;
    unsigned position = 0;
    float phase = 0;
    int64_t played[3] = {0};
    for (;;) {
        rover_cue cue;
        if (!tone && xQueueReceive(cues,&cue,0) == pdTRUE) {
            int64_t now = esp_timer_get_time();
            if (!played[cue] || now-played[cue] > 10000000) {
                played[cue] = now;
                tone = melodies[cue];
                ESP_LOGI(TAG,"Speaker cue: %s",cue_names[cue]);
            }
        }
        size_t bytes = xStreamBufferReceive(decoded,block,sizeof(block),tone ? 0 : pdMS_TO_TICKS(10));
        if (!tone && !bytes) continue;
        if (tone) {
            memset((uint8_t *)block+bytes,0,sizeof(block)-bytes);
            bytes = sizeof(block);
            for (unsigned i=0; i<480 && tone; i++) {
                unsigned duration = tone->ms*48;
                if (position < duration) {
                    // Round off both ends of each note and let it decay like a soft bell.
                    float attack = fminf(1,position/384.f);
                    float release = (duration-position)/(float)duration;
                    int mix = block[i] + (int)(4200*attack*release*sinf(phase));
                    block[i] = mix>INT16_MAX ? INT16_MAX : mix<INT16_MIN ? INT16_MIN : mix;
                    phase += tone->hz*(6.2831853f/48000.f);
                    if (phase>=6.2831853f) phase-=6.2831853f;
                }
                if (++position == duration+960) {
                    position=0; phase=0;
                    if (!(++tone)->hz) tone=NULL;
                }
            }
        }
        if (esp_codec_dev_write(codec,block,bytes)!=0) {
            ESP_LOGW(TAG,"Speaker output write failed");
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

bool rover_audio_init(i2c_master_bus_handle_t bus)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channels.auto_clear = true;
    channels.dma_frame_num = 240;
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.mclk = 13, .bclk = 12, .ws = 10, .dout = 9, .din = 11},
    };
    if (i2c_master_probe(bus, ES8311_CODEC_DEFAULT_ADDR >> 1, 100) != ESP_OK ||
        i2s_new_channel(&channels, &tx, &rx) != ESP_OK ||
        i2s_channel_init_std_mode(tx, &std) != ESP_OK || i2s_channel_init_std_mode(rx, &std) != ESP_OK ||
        i2s_channel_enable(tx) != ESP_OK || i2s_channel_enable(rx) != ESP_OK) return false;
    audio_codec_i2s_cfg_t i2s = {.port = I2S_NUM_0, .tx_handle = tx, .rx_handle = rx};
    audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    es8311_codec_cfg_t es = {
        .ctrl_if = audio_codec_new_i2c_ctrl(&i2c), .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH, .pa_pin = 53, .use_mclk = true, .no_dac_ref = true,
        .hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3}, .mclk_div = 256,
    };
    if (!es.ctrl_if || !es.gpio_if) return false;
    esp_codec_dev_cfg_t device = {.codec_if = es8311_codec_new(&es), .data_if = audio_codec_new_i2s_data(&i2s),
                                  .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT};
    if (!device.codec_if || !device.data_if) return false;
    codec = esp_codec_dev_new(&device);
    esp_codec_dev_sample_info_t format = {.sample_rate = 48000, .channel = 1, .bits_per_sample = 16};
    if (!codec || esp_codec_dev_open(codec, &format) != 0) return false;
    nvs_handle_t nv;
    uint16_t saved;
    if (nvs_open("audio", NVS_READONLY, &nv) == ESP_OK) {
        if (nvs_get_u16(nv, "speaker", &saved) == ESP_OK && (saved & 127) <= 100 && saved < 512)
            atomic_store(&settings, saved);
        nvs_close(nv);
    }
    if (esp_codec_dev_set_in_gain(codec,rover.mic_gain_db) || esp_codec_dev_set_out_vol(codec,rover_speaker_get().volume)) return false;
    if (rover.speaker) {
        decoded = xStreamBufferCreate(5760,1);
        cues = xQueueCreate(4,sizeof(rover_cue));
        if (!decoded || !cues || xTaskCreate(output_audio,"speaker output",6144,NULL,6,NULL)!=pdPASS) {
            if (cues) vQueueDelete(cues);
            if (decoded) vStreamBufferDelete(decoded);
            cues=NULL; decoded=NULL;
            return false;
        }
    }
    return true;
}

static void microphone(void *arg)
{
    esp_opus_enc_config_t cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
    cfg.sample_rate = 48000;
    cfg.channel = 1;
    cfg.bitrate = rover.mic_kbps * 1000;
    cfg.complexity = 1;
    void *enc = NULL;
    int in_size = 0, out_size = 0;
    rtsp_publisher pub = {.fd = -1};
    uint8_t *pcm = NULL, *opus = NULL;
    if (esp_opus_enc_open(&cfg, sizeof(cfg), &enc) != 0 ||
        esp_opus_enc_get_frame_size(enc, &in_size, &out_size) != 0) goto done;
    pcm = malloc(in_size);
    opus = malloc(out_size);
    if (!pcm || !opus) goto done;
    uint32_t timestamp = 0;
    for (;;) {
        if (pub.fd < 0) {
            atomic_store(&mic_status, "connecting");
            if (!rtsp_publish_mic(&pub, rover.host, rover.name)) {
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            ESP_LOGI(TAG, "Publishing microphone Opus at 48 kHz");
        }
        esp_audio_enc_in_frame_t input = {.buffer = pcm, .len = in_size};
        esp_audio_enc_out_frame_t output = {.buffer = opus, .len = out_size};
        if (esp_codec_dev_read(codec, pcm, in_size) != 0 ||
            esp_opus_enc_process(enc, &input, &output) != ESP_AUDIO_ERR_OK) break;
        if (!rtsp_send_opus(&pub, opus, output.encoded_bytes, timestamp)) rtsp_publish_close(&pub);
        else atomic_store(&mic_status, "running");
        timestamp += in_size / sizeof(int16_t);
    }
done:
    atomic_store(&mic_status, "stopped");
    ESP_LOGE(TAG, "Microphone stopped");
    rtsp_publish_close(&pub);
    if (enc) esp_opus_enc_close(enc);
    free(pcm);
    free(opus);
    vTaskDeleteWithCaps(NULL);
}

static size_t rtp_payload(uint8_t *packet, int len, int pt, uint8_t **payload)
{
    if (len < 12 || packet[0] >> 6 != 2 || (packet[1] & 127) != pt) return 0;
    int offset = 12 + 4 * (packet[0] & 15);
    if ((packet[0] & 16) != 0) {
        if (offset + 4 > len) return 0;
        offset += 4 + 4 * ((packet[offset+2] << 8) + packet[offset+3]);
    }
    if ((packet[0] & 32) != 0) len -= packet[len-1];
    if (offset >= len) return 0;
    *payload = packet + offset;
    return len - offset;
}

static void speaker(void *arg)
{
    const char *url = arg;
    uint8_t *pcm = malloc(5760), *packet = malloc(1600);
    esp_opus_dec_cfg_t cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    cfg.sample_rate = 48000;
    cfg.channel = 1;
    cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_INVALID;
    void *dec = NULL;
    if (!pcm || !packet || esp_opus_dec_open(&cfg, sizeof(cfg), &dec) != ESP_AUDIO_ERR_OK) goto done;
    for (;;) {
        rtsp_listener l;
        atomic_store(&playback_status, "connecting");
        if (rtsp_listen_open(&l, rover.host, url)) {
            int64_t keepalive = esp_timer_get_time(), last_packet = keepalive;
            int previous = -1;
            uint32_t last_timestamp = 0;
            int64_t expected = 0;
            unsigned received = 0, missing = 0, stale = 0;
            int peak = 0;
            esp_opus_dec_reset(dec);
            while (true) {
                int n = recv(l.rtp, packet, 1600, 0);
                int64_t now = esp_timer_get_time();
                if (now - keepalive > 15000000) {
                    if (!rtsp_listen_keepalive(&l, url)) break;
                    keepalive = now;
                }
                if (n <= 0) {
                    if (now - last_packet > 8000000) break;
                    continue;
                }
                uint8_t *payload;
                size_t size = rtp_payload(packet, n, l.payload_type, &payload);
                if (!size) continue;
                int seq = (packet[2] << 8) | packet[3];
                if (previous >= 0 && (int16_t)(seq - previous) <= 0) continue;
                uint32_t net_timestamp;
                memcpy(&net_timestamp, packet + 4, sizeof(net_timestamp));
                uint32_t stamp = ntohl(net_timestamp);
                if (previous < 0) expected = now;
                else {
                    missing += (uint16_t)(seq - previous) - 1;
                    expected += (int32_t)(stamp - last_timestamp) * 1000000LL / 48000;
                    if (expected > now) expected = now;
                }
                bool first = previous < 0;
                previous = seq;
                last_timestamp = stamp;
                last_packet = now;
                if (now - expected > 120000) {
                    stale++;
                    // Re-anchor after a long outage once the socket has drained.
                    uint8_t pending;
                    if (recv(l.rtp, &pending, 1, MSG_PEEK | MSG_DONTWAIT) <= 0) expected = now;
                    continue;
                }
                esp_audio_dec_in_raw_t raw = {.buffer = payload, .len = size};
                esp_audio_dec_out_frame_t out = {.buffer = pcm, .len = 5760};
                esp_audio_dec_info_t info = {0};
                if (esp_opus_dec_decode(dec, &raw, &out, &info) != ESP_AUDIO_ERR_OK) continue;
                size_t written=0;
                while (written<out.decoded_size)
                    written+=xStreamBufferSend(decoded,pcm+written,out.decoded_size-written,portMAX_DELAY);
                const int16_t *samples = (const int16_t *)pcm;
                for (size_t i = 0; i < out.decoded_size / sizeof(*samples); i++) {
                    int amplitude = abs(samples[i]);
                    if (amplitude > peak) peak = amplitude;
                }
                if (++received % 3000 == 0) {
                    ESP_LOGI(TAG, "Speaker: 3000 packets played, %u missing, %u late, peak %d", missing, stale, peak);
                    missing = stale = 0;
                    peak = 0;
                }
                if (first) ESP_LOGI(TAG, "Speaker playing decoded Opus (%u PCM bytes)", (unsigned)out.decoded_size);
                atomic_store(&playback_status, "running");
            }
            rtsp_listen_close(&l);
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
done:
    atomic_store(&playback_status, "stopped");
    ESP_LOGE(TAG, "Speaker stopped");
    free(pcm);
    free(packet);
    vTaskDeleteWithCaps(NULL);
}

void rover_audio_start(const char *speaker_url)
{
    if (rover.mic && xTaskCreateWithCaps(microphone, "microphone", 49152, NULL, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) atomic_store(&mic_status, "stopped");
    if (rover.speaker && xTaskCreateWithCaps(speaker, "speaker", 24576, (void *)speaker_url, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) atomic_store(&playback_status, "stopped");
}
