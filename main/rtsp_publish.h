#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int fd;
    uint16_t sequence;
    uint32_t ssrc;
} rtsp_publisher;

bool rtsp_publish_url(char *url, size_t capacity, const char *host, const char *name);
bool rtsp_publish_open(rtsp_publisher *publisher, const char *host, const char *name);
bool rtsp_publish_frame(rtsp_publisher *publisher, const uint8_t *data, size_t size, uint32_t timestamp);
void rtsp_publish_close(rtsp_publisher *publisher);

bool rtsp_publish_mic(rtsp_publisher *publisher, const char *host, const char *name);
bool rtsp_send_opus(rtsp_publisher *publisher, const uint8_t *data, size_t size, uint32_t timestamp);
typedef struct {
    int control, rtp, rtcp, sequence, payload_type;
    char session[96];
} rtsp_listener;
bool rtsp_listen_open(rtsp_listener *l, const char *host, const char *url);
bool rtsp_listen_keepalive(rtsp_listener *l, const char *url);
void rtsp_listen_close(rtsp_listener *l);
