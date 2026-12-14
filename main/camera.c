#include "settings.h"
#include "camera.h"
#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "driver/ppa.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_isp_pipeline.h"
#include "esp_video_ioctl.h"
#include "esp_h264_enc_single_hw.h"
#include "esp_h264_enc_single.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rtsp_publish.h"

enum { WIDTH = 640, HEIGHT = 480, FRAME_BYTES = WIDTH * HEIGHT * 3 / 2, BUFFERS = 3 };
static const char *TAG = "camera";

static _Atomic(const char *) status = "starting";

const char *rover_camera_status(void)
{
    return atomic_load(&status);
}

static int video_ioctl(int fd, int op, void *arg, const char *label)
{
    int ret = ioctl(fd, op, arg);
    if (ret < 0) ESP_LOGE(TAG, "%s failed (errno %d)", label, errno);
    return ret;
}

static void configure_image(int fd)
{
    // The OV5647 runs its own AE loop. Its exposure control sets the target luma.
    struct v4l2_ext_control target = {.id = V4L2_CID_EXPOSURE, .value = rover.exposure_target};
    struct v4l2_ext_controls controls = {.ctrl_class = V4L2_CID_CAMERA_CLASS,
                                         .count = 1, .controls = &target};
    video_ioctl(fd, VIDIOC_S_EXT_CTRLS, &controls, "OV5647 exposure target");

    // The IPA owns color controls throughout streaming. Override the two entries
    // in the bundled OV5647 profile so its later updates use the selected values.
    const esp_ipa_config_t *stock = esp_video_isp_pipeline_enum_ipa_configs("OV5647", 0);
    if (!stock || !stock->acc || !stock->aen || stock->acc->sat_table_size != 1 ||
        stock->aen->con_table_size != 1) {
        ESP_LOGW(TAG, "Unexpected OV5647 color profile, using factory color settings");
        return;
    }
    static esp_ipa_config_t profile;
    static esp_ipa_acc_config_t color;
    static esp_ipa_aen_config_t enhancement;
    static esp_ipa_acc_sat_t sat;
    static esp_ipa_aen_con_t con;
    profile = *stock;
    color = *stock->acc;
    enhancement = *stock->aen;
    sat = color.sat_table[0];
    con = enhancement.con_table[0];
    sat.saturation = (sat.saturation * rover.saturation + 50) / 100;
    con.contrast = (con.contrast * rover.contrast + 50) / 100;
    color.sat_table = &sat;
    enhancement.con_table = &con;
    profile.acc = &color;
    profile.aen = &enhancement;
    esp_err_t err = esp_video_isp_pipeline_set_ipa_config(&profile);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "Could not apply color profile: %s", esp_err_to_name(err));
}

static bool capture(int fd)
{
    esp_cam_sensor_format_t mode = {0};
    if (video_ioctl(fd, VIDIOC_G_SENSOR_FMT, &mode, "sensor mode") < 0) return false;
    ESP_LOGI(TAG, "Sensor mode %s", mode.name);
    if (mode.width != 2 * WIDTH || mode.height != 2 * HEIGHT) return false;
    struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    format.fmt.pix.width = mode.width;
    format.fmt.pix.height = mode.height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
    if (video_ioctl(fd, VIDIOC_S_FMT, &format, "ISP format") < 0) return false;
    struct v4l2_requestbuffers req = {.type = format.type, .memory = V4L2_MEMORY_MMAP, .count = BUFFERS};
    if (video_ioctl(fd, VIDIOC_REQBUFS, &req, "capture buffers") < 0 || req.count != BUFFERS) return false;
    void *frames[BUFFERS];
    for (unsigned i = 0; i < BUFFERS; i++) {
        struct v4l2_buffer b = {.type = req.type, .memory = req.memory, .index = i};
        if (video_ioctl(fd, VIDIOC_QUERYBUF, &b, "query buffer") < 0) return false;
        frames[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        if (!frames[i] || frames[i] == MAP_FAILED || video_ioctl(fd, VIDIOC_QBUF, &b, "queue buffer") < 0) return false;
    }

    esp_h264_enc_cfg_hw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_O_UYY_E_VYY, .fps = rover.camera_fps, .gop = rover.camera_fps,
        .res = {.width = WIDTH, .height = HEIGHT},
        .rc = {.bitrate = rover.camera_kbps * 1000, .qp_min = 18, .qp_max = 40},
    };
    esp_h264_enc_handle_t enc = NULL;
    ppa_client_handle_t scaler = NULL;
    ppa_client_config_t pcfg = {.oper_type = PPA_OPERATION_SRM};
    rtsp_publisher stream = {.fd = -1};
    uint8_t *scaled = heap_caps_aligned_alloc(128, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    uint8_t *encoded = heap_caps_aligned_alloc(128, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    bool running = false, encoder_open = false;
    if (!scaled || !encoded || ppa_register_client(&pcfg, &scaler) != ESP_OK ||
        esp_h264_enc_hw_new(&cfg, &enc) != ESP_H264_ERR_OK ||
        esp_h264_enc_open(enc) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "Failed to allocate scaler or encoder");
        goto done;
    }
    encoder_open = true;
    if (video_ioctl(fd, VIDIOC_STREAMON, &format.type, "start CSI") < 0) goto done;
    running = true;
    configure_image(fd);
    ppa_srm_oper_config_t op = {
        .in = {.pic_w = mode.width, .pic_h = mode.height, .block_w = mode.width, .block_h = mode.height,
               .srm_cm = PPA_SRM_COLOR_MODE_YUV420},
        .out = {.buffer = scaled, .buffer_size = FRAME_BYTES, .pic_w = WIDTH, .pic_h = HEIGHT,
                .srm_cm = PPA_SRM_COLOR_MODE_YUV420},
        .rotation_angle = rover.rotation == 180 ? PPA_SRM_ROTATION_ANGLE_180 : PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 0.5f, .scale_y = 0.5f, .mode = PPA_TRANS_MODE_BLOCKING,
    };
    const int64_t interval = 1000000 / rover.camera_fps;
    int64_t next = 0, retry = 0;
    bool first = true;
    for (;;) {
        struct v4l2_buffer b = {.type = req.type, .memory = req.memory};
        if (video_ioctl(fd, VIDIOC_DQBUF, &b, "receive frame") < 0) break;
        int64_t now = esp_timer_get_time();
        bool due = now >= next && now >= retry;
        if (due) {
            op.in.buffer = frames[b.index];
            if (ppa_do_scale_rotate_mirror(scaler, &op) != ESP_OK) break;
        }
        if (video_ioctl(fd, VIDIOC_QBUF, &b, "release frame") < 0) break;
        if (!due) continue;
        next = (next && now - next < interval ? next : now) + interval;
        esp_h264_enc_in_frame_t input = {.raw_data = {.buffer = scaled, .len = FRAME_BYTES}};
        esp_h264_enc_out_frame_t out = {.raw_data = {.buffer = encoded, .len = FRAME_BYTES}};
        if (esp_h264_enc_process(enc, &input, &out) != ESP_H264_ERR_OK) {
            ESP_LOGE(TAG, "Frame encoding failed");
            break;
        }
        if (first) {
            ESP_LOGI(TAG, "First 640x480 H.264 frame: %u bytes", (unsigned)out.length);
            first = false;
        }
        if (stream.fd < 0 && !rtsp_publish_open(&stream, rover.host, rover.name)) {
            atomic_store(&status, "reconnecting");
            ESP_LOGW(TAG, "RTSP publisher unavailable");
            retry = esp_timer_get_time() + 2000000;
        } else if (!rtsp_publish_frame(&stream, encoded, out.length, (uint32_t)(now * 9 / 100))) {
            atomic_store(&status, "reconnecting");
            rtsp_publish_close(&stream);
            retry = esp_timer_get_time() + 1000000;
        } else {
            atomic_store(&status, "running");
        }
    }
done:
    rtsp_publish_close(&stream);
    if (running) ioctl(fd, VIDIOC_STREAMOFF, &format.type);
    if (encoder_open) esp_h264_enc_close(enc);
    if (enc) esp_h264_enc_del(enc);
    if (scaler) ppa_unregister_client(scaler);
    free(encoded);
    free(scaled);
    return false;
}

void rover_camera_task(void *arg)
{
    const esp_video_init_csi_config_t csi = {
        .sccb_config = {.init_sccb = false, .i2c_handle = arg, .freq = 100000},
        .reset_pin = -1, .pwdn_pin = -1,
    };
    const esp_video_init_config_t config = {.csi = &csi};
    const uint32_t flags = ESP_VIDEO_INIT_FLAGS_MIPI_CSI | ESP_VIDEO_INIT_FLAGS_ISP;
    if (esp_video_init_with_flags(&config, flags) == ESP_OK) {
        int fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
        if (fd >= 0) {
            capture(fd);
            close(fd);
        }
        esp_video_deinit_with_flags(flags);
    }
    atomic_store(&status, "stopped");
    ESP_LOGW(TAG, "Camera stopped; rover control remains available");
    vTaskDelete(NULL);
}
