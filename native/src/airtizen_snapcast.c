#include "airtizen_snapcast.h"
#include "airtizen_core.h"
#include "airtizen_mdns.h"
#include <libavcodec/avcodec.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef SNAPCAST_GROUP
#define SNAPCAST_GROUP "224.0.0.251"
#define SNAPCAST_MDNS_PORT 5353
#endif
#define SNAPCAST_PORT 1704
#define MAX_MESSAGE (1 << 20)
#define QUEUE 512
#define LEAD_US 80000   /* fed this early: the output queue holds 80 ms against scheduling jitter */
#define LATE_US 150000  /* a chunk this late is dropped (the stream catches up) */
#define SAMPLES 50      /* time-sync samples, median */

enum { BASE, CODEC_HEADER, WIRE_CHUNK, SERVER_SETTINGS, TIME, HELLO };

#ifdef __native_client__
uint64_t airtizen_nacl_now_us(void);
static int64_t now_us(void) { return (int64_t)airtizen_nacl_now_us(); }
#else
static int64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
#endif

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static int g_started, g_on, g_rate, g_volume = 100, g_muted;
static unsigned g_settings; /* bumps on every set: the worker reconnects */
static char g_host[64], g_server[32], g_codec[16], g_error[96];
static const char *g_state = "off";

static void set_state(const char *state, const char *error) {
    pthread_mutex_lock(&g_lock); g_state = state;
    if (error) snprintf(g_error, sizeof(g_error), "%s", error);
    pthread_mutex_unlock(&g_lock);
    if (error && error[0]) { char note[140]; snprintf(note, sizeof(note), "Snapcast: %s", error); airtizen_core_note(note); }
}
static int current(unsigned settings) { int on; pthread_mutex_lock(&g_lock); on = g_on && g_settings == settings; pthread_mutex_unlock(&g_lock); return on; }

/* ---------- discovery: as WLED, a one-shot mDNS query answered by unicast ---------- */
static int contains(const unsigned char *data, size_t size, const unsigned char *needle, size_t length) {
    size_t i;
    for (i = 0; i + length <= size; ++i) if (!memcmp(data + i, needle, length)) return 1;
    return 0;
}
static int search(unsigned settings, struct in_addr *found) {
    static const unsigned char query[] = { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        9, '_', 's', 'n', 'a', 'p', 'c', 'a', 's', 't', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 12, 0, 1 };
    struct sockaddr_in group, peer; unsigned char reply[1500], ttl = 2; int fd, round, ok = 0;
    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return -1;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    memset(&group, 0, sizeof(group)); group.sin_family = AF_INET; group.sin_port = htons(SNAPCAST_MDNS_PORT); inet_pton(AF_INET, SNAPCAST_GROUP, &group.sin_addr);
    for (round = 0; round < 3 && !ok && current(settings); ++round) {
        int64_t until = now_us() + 1000000;
        (void)sendto(fd, query, sizeof(query), 0, (struct sockaddr *)&group, sizeof(group));
        while (!ok && now_us() < until) {
            fd_set fds; struct timeval wait = { 0, 200000 }; socklen_t length = sizeof(peer); ssize_t n;
            FD_ZERO(&fds); FD_SET(fd, &fds);
            if (select(fd + 1, &fds, NULL, NULL, &wait) <= 0) continue;
            n = recvfrom(fd, reply, sizeof(reply), 0, (struct sockaddr *)&peer, &length);
            if (n >= 12 && (reply[2] & 0x80) && contains(reply, (size_t)n, query + 12, 10)) { *found = peer.sin_addr; ok = 1; }
        }
    }
    close(fd);
    return ok ? 0 : -1;
}

/* ---------- wire format: 26-byte little-endian header, then the payload ---------- */
static uint32_t u32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static int64_t tv(const unsigned char *p) { return (int64_t)(int32_t)u32(p) * 1000000 + (int32_t)u32(p + 4); }
static int send_message(int fd, unsigned type, unsigned id, const void *payload, size_t size) {
    unsigned char head[26]; int64_t now = now_us(); size_t done = 0;
    memset(head, 0, sizeof(head));
    put16(head, type); put16(head + 2, id);
    put32(head + 6, (uint32_t)(now / 1000000)); put32(head + 10, (uint32_t)(now % 1000000));
    put32(head + 22, (uint32_t)size);
    if (send(fd, head, sizeof(head), 0) != (ssize_t)sizeof(head)) return -1;
    while (done < size) { ssize_t n = send(fd, (const char *)payload + done, size - done, 0); if (n <= 0) return -1; done += (size_t)n; }
    return 0;
}
static int send_hello(int fd) {
    char name[96], id[32], mac[24], safe[200], json[640], *o = safe; unsigned char payload[644]; const char *p; int n;
    airtizen_mdns_identity(name, sizeof(name), id, sizeof(id));
    if (strlen(id) != 12) snprintf(id, sizeof(id), "000000000001");
    snprintf(mac, sizeof(mac), "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c", id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7], id[8], id[9], id[10], id[11]);
    for (p = name[0] ? name : "AirTizen"; *p && o < safe + sizeof(safe) - 3; ++p) { if (*p == '"' || *p == '\\') *o++ = '\\'; *o++ = *p; }
    *o = 0;
    n = snprintf(json, sizeof(json), "{\"Arch\":\"armv7l\",\"ClientName\":\"Snapclient\",\"HostName\":\"%s\",\"ID\":\"%s\",\"Instance\":1,"
        "\"MAC\":\"%s\",\"OS\":\"Tizen (AirTizen)\",\"SnapStreamProtocolVersion\":2,\"Version\":\"0.28.0\"}", safe, mac, mac);
    put32(payload, (uint32_t)n); memcpy(payload + 4, json, (size_t)n);
    return send_message(fd, HELLO, 0, payload, (size_t)n + 4);
}

/* ---------- one connection ---------- */
typedef struct { int64_t at; int frames; int16_t *pcm; } chunk;
typedef struct {
    int fd, channels, rate, buffer_ms, latency_ms, codec_ok, samples, sample_pos;
    unsigned id;
    float gain;
    int64_t offsets[SAMPLES], offset, fed_until;
    chunk queue[QUEUE]; int head, count;
    AVCodecContext *flac; AVPacket *packet; AVFrame *frame;
    unsigned long dropped;
} session;

static int64_t median(session *s) {
    int64_t sorted[SAMPLES]; int i, j, n = s->samples;
    memcpy(sorted, s->offsets, sizeof(int64_t) * (size_t)n);
    for (i = 1; i < n; ++i) { int64_t v = sorted[i]; for (j = i; j > 0 && sorted[j - 1] > v; --j) sorted[j] = sorted[j - 1]; sorted[j] = v; }
    return sorted[n / 2];
}
static void enqueue(session *s, int64_t at, const int16_t *pcm, int frames) {
    chunk *c;
    if (s->count == QUEUE || frames <= 0) { ++s->dropped; return; }
    c = &s->queue[(s->head + s->count) % QUEUE];
    if (!(c->pcm = malloc((size_t)frames * (size_t)s->channels * 2))) return;
    memcpy(c->pcm, pcm, (size_t)frames * (size_t)s->channels * 2); c->at = at; c->frames = frames; ++s->count;
}
static void clear(session *s) { while (s->count) { free(s->queue[s->head].pcm); s->head = (s->head + 1) % QUEUE; --s->count; } }
static void play_due(session *s) {
    int64_t now = now_us(); char codec[16];
    snprintf(codec, sizeof(codec), "Snapcast %s", s->flac ? "FLAC" : "PCM");
    while (s->count && s->queue[s->head].at - LEAD_US <= now) {
        chunk *c = &s->queue[s->head];
        if (now - c->at > LATE_US) ++s->dropped;
        else {
            /* After a gap, silence first: the first chunk then leaves the output on time, and the queue keeps its lead. */
            if (now > s->fed_until) {
                static const int16_t quiet[2 * 4096];
                int frames = (int)((c->at - now) * s->rate / 1000000);
                while (frames > 0) { int n = frames > 4096 ? 4096 : frames; airtizen_core_feed(quiet, (size_t)n, s->channels, s->rate, s->gain, "Snapcast", codec); frames -= n; }
            }
            if (!airtizen_core_feed(c->pcm, (size_t)c->frames, s->channels, s->rate, s->gain, "Snapcast", codec)) {
                set_state("playing", NULL);
                s->fed_until = c->at + (int64_t)c->frames * 1000000 / s->rate;
            }
        }
        free(c->pcm); s->head = (s->head + 1) % QUEUE; --s->count;
    }
}
static int16_t clip(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static int decode_flac(session *s, int64_t at, const unsigned char *data, size_t size) {
    static int16_t pcm[2 * 16384];
    int got = 0;
    s->packet->data = (uint8_t *)data; s->packet->size = (int)size;
    if (avcodec_send_packet(s->flac, s->packet) < 0) return -1;
    for (;;) {
        AVFrame *f = s->frame; int i, c, ret = avcodec_receive_frame(s->flac, f), n;
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0 || f->ch_layout.nb_channels != s->channels) return -1;
        n = f->nb_samples > 16384 ? 16384 : f->nb_samples;
        for (i = 0; i < n; ++i)
            for (c = 0; c < s->channels; ++c) {
                int v;
                switch (f->format) {
                case AV_SAMPLE_FMT_S16: v = ((const int16_t *)f->data[0])[i * s->channels + c]; break;
                case AV_SAMPLE_FMT_S16P: v = ((const int16_t *)f->data[c])[i]; break;
                case AV_SAMPLE_FMT_S32: v = ((const int32_t *)f->data[0])[i * s->channels + c] >> 16; break;
                case AV_SAMPLE_FMT_S32P: v = ((const int32_t *)f->data[c])[i] >> 16; break;
                default: return -1;
                }
                pcm[i * s->channels + c] = clip(v);
            }
        enqueue(s, at + (int64_t)got * 1000000 / s->rate, pcm, n);
        got += n;
    }
    return 0;
}
static void close_codec(session *s) {
    avcodec_free_context(&s->flac); av_packet_free(&s->packet); av_frame_free(&s->frame); s->codec_ok = 0;
}
static int codec_header(session *s, const unsigned char *p, size_t size) {
    uint32_t name_size, data_size; char name[16]; const unsigned char *data; size_t k;
    close_codec(s); clear(s);
    if (size < 8 || (name_size = u32(p)) >= sizeof(name) || size < 8 + name_size) return -1;
    memcpy(name, p + 4, name_size); name[name_size] = 0;
    for (k = 0; name[k]; ++k) if (!((name[k] >= 'a' && name[k] <= 'z') || (name[k] >= '0' && name[k] <= '9'))) return -1;
    data_size = u32(p + 4 + name_size); data = p + 8 + name_size;
    if (data_size > size - 8 - name_size) return -1;
    pthread_mutex_lock(&g_lock); snprintf(g_codec, sizeof(g_codec), "%s", name); pthread_mutex_unlock(&g_lock);
    if (!strcmp(name, "pcm")) {
        /* RIFF/WAVE header: the "fmt " chunk gives the format. */
        const unsigned char *fmt = NULL; size_t i;
        for (i = 12; i + 24 <= data_size; i += 8 + u32(data + i + 4)) if (!memcmp(data + i, "fmt ", 4)) { fmt = data + i + 8; break; }
        if (!fmt || (fmt[0] | fmt[1] << 8) != 1 || (fmt[14] | fmt[15] << 8) != 16) { set_state("error", "PCM must be 16-bit: set sampleformat = 48000:16:2 on the server"); return -1; }
        s->channels = fmt[2] | fmt[3] << 8; s->rate = (int)u32(fmt + 4);
    } else if (!strcmp(name, "flac")) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_FLAC);
        const unsigned char *info = data_size >= 42 && !memcmp(data, "fLaC", 4) ? data + 8 : NULL;
        if (!info || !codec) { set_state("error", "FLAC decoder unavailable"); return -1; }
        s->rate = (int)(info[10] << 12 | info[11] << 4 | info[12] >> 4);
        s->channels = ((info[12] >> 1) & 7) + 1;
        if (!(s->flac = avcodec_alloc_context3(codec)) || !(s->packet = av_packet_alloc()) || !(s->frame = av_frame_alloc()) ||
            !(s->flac->extradata = av_mallocz(34 + AV_INPUT_BUFFER_PADDING_SIZE))) { close_codec(s); return -1; }
        memcpy(s->flac->extradata, info, 34); s->flac->extradata_size = 34;
        if (avcodec_open2(s->flac, codec, NULL) < 0) { close_codec(s); set_state("error", "FLAC stream refused"); return -1; }
    } else {
        char why[96]; snprintf(why, sizeof(why), "codec %s not supported: set codec = flac or pcm on the server", name);
        set_state("error", why); return -1;
    }
    if (s->channels < 1 || s->channels > 2 || s->rate < 8000 || s->rate > 192000) { close_codec(s); set_state("error", "only mono or stereo streams play"); return -1; }
    pthread_mutex_lock(&g_lock); g_rate = s->rate; pthread_mutex_unlock(&g_lock);
    s->codec_ok = 1; set_state("ready", "");
    return 0;
}
static int json_int(const char *json, const char *key, int fallback) {
    const char *p = strstr(json, key); return p ? atoi(p + strlen(key)) : fallback;
}
static void server_settings(session *s, const unsigned char *p, size_t size) {
    char json[512]; uint32_t n; int volume, muted;
    if (size < 4 || (n = u32(p)) > size - 4 || n >= sizeof(json)) return;
    memcpy(json, p + 4, n); json[n] = 0;
    s->buffer_ms = json_int(json, "\"bufferMs\":", 1000); s->latency_ms = json_int(json, "\"latency\":", 0);
    volume = json_int(json, "\"volume\":", 100); muted = strstr(json, "\"muted\":true") != NULL;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    /* As snapclient's software mixer: exponential, 100 = unity (never above). */
    s->gain = muted ? 0 : (float)((pow(10.0, volume / 100.0) - 1) / 9);
    pthread_mutex_lock(&g_lock); g_volume = volume; g_muted = muted; pthread_mutex_unlock(&g_lock);
}
static int handle(session *s, const unsigned char *head, const unsigned char *p, size_t size, int64_t received) {
    unsigned type = head[0] | head[1] << 8;
    if (type == TIME && size >= 8) {
        /* c2s (server receive - our send, measured by the server) and s2c (our receive -
         * server send): their half difference is the server clock minus ours. */
        int64_t c2s = tv(p), s2c = received - tv(head + 6);
        s->offsets[s->sample_pos] = (c2s - s2c) / 2; s->sample_pos = (s->sample_pos + 1) % SAMPLES;
        if (s->samples < SAMPLES) ++s->samples;
        s->offset = median(s);
    } else if (type == SERVER_SETTINGS) server_settings(s, p, size);
    else if (type == CODEC_HEADER) return codec_header(s, p, size);
    else if (type == WIRE_CHUNK && size >= 12 && s->codec_ok && s->samples >= 3) {
        uint32_t n = u32(p + 8); int64_t at;
        if (n > size - 12) return -1;
        at = tv(p) + (int64_t)(s->buffer_ms - s->latency_ms) * 1000 - s->offset; /* our clock */
        if (s->flac) return decode_flac(s, at, p + 12, n);
        enqueue(s, at, (const int16_t *)(p + 12), (int)(n / (2u * (unsigned)s->channels)));
    }
    return 0;
}
static void run(int fd, unsigned settings) {
    static unsigned char buffer[MAX_MESSAGE + 26];
    session s; size_t have = 0; int64_t next_time = 0; int quick = 20;
    memset(&s, 0, sizeof(s)); s.fd = fd; s.buffer_ms = 1000; s.gain = 1; s.channels = 2; s.rate = 48000;
    if (send_hello(fd)) return;
    set_state("ready", "");
    while (current(settings)) {
        fd_set r; struct timeval wait; int64_t now = now_us(), until = next_time;
        ssize_t n;
        if (now >= next_time) {
            unsigned char zero[8] = { 0 };
            if (send_message(fd, TIME, ++s.id, zero, sizeof(zero))) break;
            next_time = now + (quick > 0 ? (--quick, 50000) : 1000000); until = next_time;
        }
        if (s.count && s.queue[s.head].at - LEAD_US < until) until = s.queue[s.head].at - LEAD_US;
        if (until > now + 100000) until = now + 100000; /* notice switch-off quickly */
        wait.tv_sec = 0; wait.tv_usec = until > now ? (long)(until - now) : 0;
        FD_ZERO(&r); FD_SET(fd, &r);
        if (select(fd + 1, &r, NULL, NULL, &wait) < 0 && errno != EINTR) break;
        if (FD_ISSET(fd, &r)) {
            size_t used = 0; int64_t received = now_us();
            if ((n = recv(fd, buffer + have, sizeof(buffer) - have, 0)) <= 0) { set_state("error", "server closed the connection"); break; }
            have += (size_t)n;
            while (have - used >= 26) {
                uint32_t size = u32(buffer + used + 22);
                if (size > MAX_MESSAGE) { have = 0; used = 0; goto done; }
                if (have - used < 26 + size) break;
                if (handle(&s, buffer + used, buffer + used + 26, size, received)) { set_state("error", g_error[0] ? NULL : "stream format not understood"); goto done; }
                used += 26 + size;
            }
            memmove(buffer, buffer + used, have - used); have -= used;
        }
        play_due(&s);
    }
done:
    clear(&s); close_codec(&s);
    airtizen_core_feed_end();
}

static int connect_to(struct in_addr address, int port, unsigned settings) {
    struct sockaddr_in a; int fd = socket(AF_INET, SOCK_STREAM, 0), flags, yes = 1, k;
    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr = address;
    flags = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) { close(fd); return -1; }
    for (k = 0; k < 30 && current(settings); ++k) {
        fd_set w; struct timeval wait = { 0, 100000 }; int error = 0; socklen_t len = sizeof(error);
        FD_ZERO(&w); FD_SET(fd, &w);
        if (select(fd + 1, NULL, &w, NULL, &wait) != 1) continue;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
        if (error) break;
        fcntl(fd, F_SETFL, flags);
#ifdef TCP_NODELAY
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#endif
        return fd;
    }
    close(fd); return -1;
}
static void *worker(void *unused) {
    (void)unused;
    for (;;) {
        unsigned settings; char host[64]; struct in_addr address; int port = SNAPCAST_PORT, fd;
        pthread_mutex_lock(&g_lock);
        while (!g_on) { g_state = "off"; pthread_cond_wait(&g_wake, &g_lock); }
        settings = g_settings; snprintf(host, sizeof(host), "%s", g_host);
        pthread_mutex_unlock(&g_lock);
        if (host[0]) {
            char *colon = strchr(host, ':');
            if (colon) { *colon = 0; port = atoi(colon + 1); }
            inet_pton(AF_INET, host, &address);
        } else {
            set_state("searching", NULL);
            if (search(settings, &address)) {
                set_state("none", NULL);
                pthread_mutex_lock(&g_lock);
                if (g_on && g_settings == settings) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 10; pthread_cond_timedwait(&g_wake, &g_lock, &t); }
                pthread_mutex_unlock(&g_lock);
                continue;
            }
        }
        pthread_mutex_lock(&g_lock); inet_ntop(AF_INET, &address, g_server, 16); snprintf(g_server + strlen(g_server), sizeof(g_server) - strlen(g_server), ":%d", port); pthread_mutex_unlock(&g_lock);
        set_state("connecting", NULL);
        if ((fd = connect_to(address, port, settings)) >= 0) { run(fd, settings); close(fd); }
        else if (current(settings)) set_state("error", "server not reachable");
        /* Retry after 3 s unless switched off or changed. */
        pthread_mutex_lock(&g_lock);
        if (g_on && g_settings == settings) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 3; pthread_cond_timedwait(&g_wake, &g_lock, &t); }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

int airtizen_snapcast_set(const char *csv) {
    char host[64] = ""; int on; const char *p;
    if (!csv || (csv[0] != '0' && csv[0] != '1') || (csv[1] && csv[1] != ',')) return -1;
    on = csv[0] == '1';
    if (csv[1]) {
        struct in_addr a; char ip[64]; char *colon; int port;
        if (strlen(csv + 2) >= sizeof(host)) return -1;
        for (p = csv + 2; *p; ++p) if (!((*p >= '0' && *p <= '9') || *p == '.' || *p == ':')) return -1;
        snprintf(host, sizeof(host), "%s", csv + 2); snprintf(ip, sizeof(ip), "%s", host);
        if ((colon = strchr(ip, ':'))) { *colon = 0; port = atoi(colon + 1); if (port <= 0 || port > 65535) return -1; }
        if (host[0] && inet_pton(AF_INET, ip, &a) != 1) return -1;
    }
    pthread_mutex_lock(&g_lock);
    if (g_on != on || strcmp(g_host, host)) {
        g_on = on; snprintf(g_host, sizeof(g_host), "%s", host); ++g_settings; g_error[0] = 0; g_server[0] = 0;
        if (on && !g_started) {
            pthread_t thread;
            if (pthread_create(&thread, NULL, worker, NULL)) { g_on = 0; pthread_mutex_unlock(&g_lock); return -1; }
            pthread_detach(thread); g_started = 1;
        }
        pthread_cond_broadcast(&g_wake);
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}
void airtizen_snapcast_json(char *out, size_t capacity) {
    pthread_mutex_lock(&g_lock);
    snprintf(out, capacity, "{\"ok\":true,\"state\":\"%s\",\"server\":\"%s\",\"codec\":\"%s\",\"rate\":%d,\"volume\":%d,\"muted\":%s,\"error\":\"%s\"}",
        g_on ? g_state : "off", g_server, g_codec, g_rate, g_volume, g_muted ? "true" : "false", g_error);
    pthread_mutex_unlock(&g_lock);
}
