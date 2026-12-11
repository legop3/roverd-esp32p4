#include "rtsp_publish.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "esp_random.h"
#include "esp_log.h"

static bool write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        int n = send(fd, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

static bool request(int fd, int seq, const char *method, const char *url,
                    const char *headers, const char *body, char session[96], char *sdp, size_t capacity, int *server_port)
{
    char wire[1200];
    int len = snprintf(wire, sizeof(wire), "%s %s RTSP/1.0\r\nCSeq: %d\r\n%sContent-Length: %u\r\n\r\n%s",
                       method, url, seq, headers, (unsigned)strlen(body), body);
    if (len < 0 || len >= sizeof(wire) || !write_all(fd, wire, len)) return false;
    // Leave following RTP bytes on the socket when the server starts streaming.
    size_t used = 0;
    while (used < sizeof(wire) - 1) {
        if (recv(fd, wire + used, 1, 0) != 1) return false;
        used++;
        if (used >= 4 && !memcmp(wire + used - 4, "\r\n\r\n", 4)) break;
    }
    wire[used] = 0;
    if (!strstr(wire, "\r\n\r\n") || strncmp(wire, "RTSP/1.0 200 ", 13)) {
        ESP_LOGW("rtsp", "%s rejected: %.12s", method, wire);
        return false;
    }
    size_t content = 0;
    char *save = NULL;
    if (session) session[0] = 0;
    for (char *line = strtok_r(wire, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        if (!strncasecmp(line, "Content-Length:", 15)) content = strtoul(line + 15, NULL, 10);
        if (server_port && !strncasecmp(line, "Transport:", 10)) {
            const char *port = strstr(line, "server_port=");
            if (port) *server_port = atoi(port + 12);
        }
        if (session && !strncasecmp(line, "Session:", 8)) {
            char *value = line + 8;
            while (*value == ' ') value++;
            size_t count = strcspn(value, "; ");
            if (!count || count >= 96) return false;
            memcpy(session, value, count);
            session[count] = 0;
        }
    }
    if (session && !session[0]) return false;
    if (content) {
        if (!sdp || content >= capacity) return false;
        size_t pos = 0;
        while (pos < content) {
            int n = recv(fd, sdp + pos, content - pos, 0);
            if (n <= 0) return false;
            pos += n;
        }
        sdp[pos] = 0;
    }
    return true;
}

void rtsp_publish_close(rtsp_publisher *p)
{
    if (p->fd >= 0) close(p->fd);
    p->fd = -1;
}

bool rtsp_publish_url(char *url, size_t capacity, const char *host, const char *name)
{
    int n = snprintf(url, capacity, "rtsp://%s:8554/", host);
    if (n < 0 || (size_t)n >= capacity) return false;
    for (const unsigned char *s = (const unsigned char *)name; *s; ++s) {
        if ((size_t)n + 3 >= capacity) return false;
        if (isalnum(*s) || strchr("-._~", *s)) url[n++] = *s;
        else n += snprintf(url + n, capacity - n, "%%%02X", *s);
    }
    url[n] = 0;
    return true;
}

static int connect_rtsp(const char *host)
{
    int fd;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *addr;
    if (getaddrinfo(host, "8554", &hints, &addr)) return -1;
    fd = socket(addr->ai_family, addr->ai_socktype, 0);
    struct timeval timeout = {.tv_sec = 2};
    if (fd >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    }
    bool ok = fd >= 0 && connect(fd, addr->ai_addr, addr->ai_addrlen) == 0;
    freeaddrinfo(addr);
    if (!ok && fd >= 0) close(fd);
    return ok ? fd : -1;
}

static bool publish(rtsp_publisher *p, const char *host, const char *name, bool audio)
{
    char url[384], track[400], headers[160], session[96];
    if (!rtsp_publish_url(url, sizeof(url), host, name)) return false;
    if (audio) {
        if (strlen(url) + 6 >= sizeof(url)) return false;
        strcat(url, "-audio");
    }
    snprintf(track, sizeof(track), "%s/trackID=0", url);
    p->fd = connect_rtsp(host);
    bool ok = p->fd >= 0;
    const char *sdp = "v=0\r\no=- 0 0 IN IP4 0.0.0.0\r\ns=Rover camera\r\nt=0 0\r\n"
                      "m=video 0 RTP/AVP 96\r\nc=IN IP4 0.0.0.0\r\na=rtpmap:96 H264/90000\r\n"
                      "a=fmtp:96 packetization-mode=1\r\na=control:trackID=0\r\n";
    if (audio) sdp = "v=0\r\no=- 0 0 IN IP4 0.0.0.0\r\ns=Rover mic\r\nt=0 0\r\n"
                     "m=audio 0 RTP/AVP 96\r\nc=IN IP4 0.0.0.0\r\na=rtpmap:96 opus/48000/2\r\n"
                     "a=fmtp:96 sprop-stereo=0\r\na=control:trackID=0\r\n";
    if (ok) ok = request(p->fd, 1, "ANNOUNCE", url, "Content-Type: application/sdp\r\n", sdp, NULL, NULL, 0, NULL);
    if (ok) ok = request(p->fd, 2, "SETUP", track, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1;mode=record\r\n", "", session, NULL, 0, NULL);
    if (ok) {
        snprintf(headers, sizeof(headers), "Session: %s\r\n", session);
        ok = request(p->fd, 3, "RECORD", url, headers, "", NULL, NULL, 0, NULL);
    }
    if (!ok) rtsp_publish_close(p);
    p->ssrc = esp_random();
    p->sequence = (uint16_t)esp_random();
    return ok;
}

bool rtsp_publish_open(rtsp_publisher *p, const char *host, const char *name)
{
    return publish(p, host, name, false);
}

bool rtsp_publish_mic(rtsp_publisher *p, const char *host, const char *name)
{
    return publish(p, host, name, true);
}

bool rtsp_send_opus(rtsp_publisher *p, const uint8_t *data, size_t size, uint32_t ts)
{
    uint8_t packet[1516] = {'$', 0};
    if (!size || size > sizeof(packet) - 16) return false;
    uint16_t len = htons(12 + size), seq = htons(p->sequence++);
    uint32_t time = htonl(ts), id = htonl(p->ssrc);
    memcpy(packet + 2, &len, 2);
    packet[4] = 0x80;
    packet[5] = 96;
    memcpy(packet + 6, &seq, 2);
    memcpy(packet + 8, &time, 4);
    memcpy(packet + 12, &id, 4);
    memcpy(packet + 16, data, size);
    uint8_t reports[256];
    recv(p->fd, reports, sizeof(reports), MSG_DONTWAIT);
    return write_all(p->fd, packet, size + 16);
}

static const uint8_t *start_code(const uint8_t *p, const uint8_t *end)
{
    while (end - p >= 3 && (p[0] || p[1] || p[2] != 1)) ++p;
    return end - p >= 3 ? p : end;
}

bool rtsp_publish_frame(rtsp_publisher *p, const uint8_t *data, size_t size, uint32_t ts)
{
    const uint8_t *end = data + size, *prefix = start_code(data, end);
    if (prefix == end) return false;
    while (prefix < end) {
        const uint8_t *nal = prefix + 3;
        prefix = start_code(nal, end);
        const uint8_t *limit = prefix;
        while (limit > nal && limit[-1] == 0) --limit;
        if (limit == nal) continue;
        bool fragment = limit - nal > 1400;
        const uint8_t *src = nal + fragment;
        while (src < limit) {
            uint8_t packet[1420] = {'$', 0, 0, 0, 0x80, 96};
            size_t left = limit - src, chunk = left > 1400 ? 1400 : left;
            size_t offset = 16;
            if (fragment) {
                packet[offset++] = (nal[0] & 0xe0) | 28;
                packet[offset++] = (nal[0] & 31) | (src == nal + 1 ? 128 : 0) | (chunk == left ? 64 : 0);
            }
            if (chunk == left && prefix == end) packet[5] |= 128;
            uint16_t length = htons(offset + chunk - 4), seq = htons(p->sequence++);
            uint32_t stamp = htonl(ts), id = htonl(p->ssrc);
            memcpy(packet + 2, &length, 2);
            memcpy(packet + 6, &seq, 2);
            memcpy(packet + 8, &stamp, 4);
            memcpy(packet + 12, &id, 4);
            memcpy(packet + offset, src, chunk);
            if (!write_all(p->fd, packet, offset + chunk)) return false;
            src += chunk;
        }
    }
    // Consume interleaved RTCP receiver reports so the TCP receive window stays open.
    char report[512];
    recv(p->fd, report, sizeof(report), MSG_DONTWAIT);
    return true;
}

void rtsp_listen_close(rtsp_listener *l)
{
    if (l->control >= 0) close(l->control);
    if (l->rtp >= 0) close(l->rtp);
    if (l->rtcp >= 0) close(l->rtcp);
    l->control = l->rtp = l->rtcp = -1;
}

static int bind_udp(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (fd >= 0 && bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

bool rtsp_listen_open(rtsp_listener *l, const char *host, const char *url)
{
    char sdp[1536] = "", track[512] = "", headers[160];
    l->control = connect_rtsp(host);
    l->rtp = l->rtcp = -1;
    l->sequence = 1;
    l->payload_type = -1;
    if (l->control < 0 || !request(l->control, l->sequence++, "DESCRIBE", url,
        "Accept: application/sdp\r\n", "", NULL, sdp, sizeof(sdp), NULL)) goto fail;
    char *save = NULL;
    bool audio = false;
    for (char *line = strtok_r(sdp, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        if (!strncmp(line, "m=", 2)) audio = !strncmp(line, "m=audio ", 8);
        if (!audio) continue;
        int pt;
        char codec[48];
        if (sscanf(line, "a=rtpmap:%d %47s", &pt, codec) == 2 && !strncasecmp(codec, "opus/48000", 10))
            l->payload_type = pt;
        if (!strncmp(line, "a=control:", 10)) {
            char *path = line + 10;
            int n = !strncmp(path, "rtsp://", 7) ? snprintf(track, sizeof(track), "%s", path)
                                                  : snprintf(track, sizeof(track), "%s/%s", url, path);
            if (n < 0 || n >= sizeof(track)) goto fail;
        }
    }
    if (!track[0] || l->payload_type < 0 || l->payload_type > 127) goto fail;
    int port = 20000 + (esp_random() % 16000) * 2;
    l->rtp = bind_udp(port);
    l->rtcp = bind_udp(port + 1);
    if (l->rtp < 0 || l->rtcp < 0) goto fail;
    struct timeval timeout = {.tv_sec = 3};
    setsockopt(l->rtp, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    snprintf(headers, sizeof(headers), "Transport: RTP/AVP;unicast;client_port=%d-%d\r\n", port, port + 1);
    int server_port = 0;
    if (!request(l->control, l->sequence++, "SETUP", track, headers, "", l->session, NULL, 0, &server_port) ||
        server_port < 1 || server_port > 65535) goto fail;
    struct sockaddr_in peer;
    socklen_t len = sizeof(peer);
    if (getpeername(l->control, (struct sockaddr *)&peer, &len) != 0) goto fail;
    peer.sin_port = htons(server_port);
    if (connect(l->rtp, (struct sockaddr *)&peer, len) < 0) goto fail;
    snprintf(headers, sizeof(headers), "Session: %s\r\n", l->session);
    if (request(l->control, l->sequence++, "PLAY", url, headers, "", NULL, NULL, 0, NULL)) return true;
fail:
    rtsp_listen_close(l);
    return false;
}

bool rtsp_listen_keepalive(rtsp_listener *l, const char *url)
{
    char headers[128];
    snprintf(headers, sizeof(headers), "Session: %s\r\n", l->session);
    return request(l->control, l->sequence++, "OPTIONS", url, headers, "", NULL, NULL, 0, NULL);
}
