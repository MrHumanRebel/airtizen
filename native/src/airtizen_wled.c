#include "airtizen_wled.h"
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef WLED_GROUP
#define WLED_GROUP "224.0.0.251"
#define WLED_MDNS_PORT 5353
#define WLED_HTTP_PORT 80
#endif
#define REALTIME_PORT 21324
#define LIGHTS 8
#define MAX_LEDS 1500
#define CHUNK 480 /* LEDs per DNRGB datagram (WLED takes up to 489) */
#define FRAME_MS 50
/* Seconds WLED waits after the last frame before it returns to its own
 * effect: stopping needs no restore message. */
#define HOLD_S 2

void airtizen_core_note(const char *message);

typedef struct { struct in_addr address; char name[33]; int leds; } light;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static int g_started, g_mode, g_brightness = 100, g_light, g_count, g_light_count;
static unsigned char g_colors[AIRTIZEN_WLED_COLORS][3];
static light g_lights[LIGHTS];
static const char *g_state = "idle";
static void *worker(void *unused);

int airtizen_wled_set(const char *csv) {
    int mode, brightness, which, used = 0, count = 0; unsigned char colors[AIRTIZEN_WLED_COLORS][3];
    if (!csv || sscanf(csv, "%1d,%3d,%1d%n", &mode, &brightness, &which, &used) != 3 || mode < 0 || mode > 2 ||
        brightness < 5 || brightness > 100 || which < 0 || which >= LIGHTS) return -1;
    for (csv += used; *csv; csv += 7) {
        unsigned r, g, b; int i;
        if (*csv != ',' || count == AIRTIZEN_WLED_COLORS) return -1;
        for (i = 1; i < 7; ++i) if (!((csv[i] >= '0' && csv[i] <= '9') || (csv[i] >= 'a' && csv[i] <= 'f'))) return -1;
        if (sscanf(csv + 1, "%2x%2x%2x", &r, &g, &b) != 3) return -1;
        colors[count][0] = (unsigned char)r; colors[count][1] = (unsigned char)g; colors[count++][2] = (unsigned char)b;
    }
    if (mode == 2 && !count) return -1;
    pthread_mutex_lock(&g_lock);
    if (!g_started && mode) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, worker, NULL)) { pthread_mutex_unlock(&g_lock); return -1; }
        pthread_detach(thread); g_started = 1;
    }
    g_mode = mode; g_brightness = brightness; g_light = which;
    if (count) { memcpy(g_colors, colors, sizeof(colors)); g_count = count; }
    pthread_cond_broadcast(&g_wake);
    pthread_mutex_unlock(&g_lock);
    return 0;
}
void airtizen_wled_json(char *out, size_t capacity) {
    int which; char name[80]; size_t i, n = 0;
    pthread_mutex_lock(&g_lock);
    which = g_light < g_light_count ? g_light : 0;
    /* The name is the user's: keep only characters that need no JSON escape. */
    for (i = 0; g_light_count && g_lights[which].name[i] && n < sizeof(name) - 1; ++i) {
        char c = g_lights[which].name[i];
        if (c >= 0x20 && c != '"' && c != '\\') name[n++] = c;
    }
    name[n] = 0;
    snprintf(out, capacity, "{\"ok\":true,\"state\":\"%s\",\"lights\":%d,\"light\":%d,\"model\":\"%s\",\"leds\":%d}",
             g_state, g_light_count, which, name, g_light_count ? g_lights[which].leds : 0);
    pthread_mutex_unlock(&g_lock);
}

static double seconds(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static void set_state(const char *state) { pthread_mutex_lock(&g_lock); g_state = state; pthread_mutex_unlock(&g_lock); }
static int mode_now(void) { int v; pthread_mutex_lock(&g_lock); v = g_mode; pthread_mutex_unlock(&g_lock); return v; }

/* GET path from the light's web server; the body, or -1. */
static int http_get(struct in_addr address, const char *path, char *body, size_t capacity) {
    struct sockaddr_in to; struct timeval timeout = { 1, 500000 }; char request[160]; size_t got = 0; ssize_t n; char *start;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(WLED_HTTP_PORT); to.sin_addr = address;
    snprintf(request, sizeof(request), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, inet_ntoa(address));
    if (connect(fd, (struct sockaddr *)&to, sizeof(to)) || send(fd, request, strlen(request), 0) < 0) { close(fd); return -1; }
    while (got + 1 < capacity && (n = recv(fd, body + got, capacity - 1 - got, 0)) > 0) got += (size_t)n;
    close(fd); body[got] = 0;
    if (strncmp(body, "HTTP/1.", 7) || strncmp(body + 9, "200", 3) || !(start = strstr(body, "\r\n\r\n"))) return -1;
    memmove(body, start + 4, strlen(start + 4) + 1);
    return 0;
}
static int contains(const unsigned char *data, size_t size, const unsigned char *what, size_t length) {
    size_t i;
    for (i = 0; i + length <= size; ++i) if (!memcmp(data + i, what, length)) return 1;
    return 0;
}
static int number(const char *json, const char *key, int fallback) {
    const char *p = json ? strstr(json, key) : NULL;
    if (!p) return fallback;
    p += strlen(key); while (*p == ' ' || *p == ':') ++p;
    return (*p >= '0' && *p <= '9') ? atoi(p) : fallback;
}
/* Name and LED count from /json/info. */
static int describe_light(struct in_addr address, light *out) {
    static char body[8192]; const char *p; size_t i = 0;
    if (http_get(address, "/json/info", body, sizeof(body))) return -1;
    out->address = address; out->leds = number(strstr(body, "\"leds\""), "\"count\"", 0);
    if (out->leds < 1) return -1;
    if (out->leds > MAX_LEDS) out->leds = MAX_LEDS;
    out->name[0] = 0;
    if ((p = strstr(body, "\"name\"")) && (p = strchr(p + 6, '"')))
        for (++p; *p && *p != '"' && i < sizeof(out->name) - 1; ++p) { if (*p == '\\' && p[1]) ++p; out->name[i++] = *p; }
    out->name[i] = 0;
    if (!out->name[0]) snprintf(out->name, sizeof(out->name), "WLED");
    return 0;
}

/* mDNS one-shot query for _wled._tcp.local from an ephemeral port: lights
 * answer by unicast to it (RFC 6762 legacy unicast). The sender of an answer
 * naming _wled is the light. */
static int search(void) {
    static const unsigned char query[] = { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        5, '_', 'w', 'l', 'e', 'd', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 12, 0, 1 };
    struct sockaddr_in group, peer; struct in_addr found[LIGHTS]; int fd, round, count = 0, i; double until;
    unsigned char ttl = 2; unsigned char reply[1500];
    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return 0;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    memset(&group, 0, sizeof(group)); group.sin_family = AF_INET; group.sin_port = htons(WLED_MDNS_PORT); inet_pton(AF_INET, WLED_GROUP, &group.sin_addr);
    for (round = 0; round < 3 && !count && mode_now(); ++round) {
        (void)sendto(fd, query, sizeof(query), 0, (struct sockaddr *)&group, sizeof(group));
        for (until = seconds() + 1.0; seconds() < until; ) {
            fd_set fds; struct timeval wait = { 0, 200000 }; socklen_t length = sizeof(peer); ssize_t n; int known = 0;
            FD_ZERO(&fds); FD_SET(fd, &fds);
            if (select(fd + 1, &fds, NULL, NULL, &wait) <= 0) continue;
            n = recvfrom(fd, reply, sizeof(reply), 0, (struct sockaddr *)&peer, &length);
            if (n < 12 || !(reply[2] & 0x80) || !contains(reply, (size_t)n, query + 12, 6)) continue; /* answers naming _wled */
            for (i = 0; i < count; ++i) known |= found[i].s_addr == peer.sin_addr.s_addr;
            if (!known && count < LIGHTS) found[count++] = peer.sin_addr;
        }
    }
    close(fd);
    /* Address order: an index means the same light next time. */
    for (i = 1; i < count; ++i) { int j = i; struct in_addr a = found[i]; for (; j > 0 && ntohl(found[j - 1].s_addr) > ntohl(a.s_addr); --j) found[j] = found[j - 1]; found[j] = a; }
    pthread_mutex_lock(&g_lock); g_light_count = 0; pthread_mutex_unlock(&g_lock);
    for (i = 0; i < count; ++i) {
        light l;
        if (describe_light(found[i], &l)) continue;
        pthread_mutex_lock(&g_lock); g_lights[g_light_count++] = l; pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_lock(&g_lock); count = g_light_count; pthread_mutex_unlock(&g_lock);
    return count;
}

/* The album's colours spread along the strip, drifting slowly (as on Govee). */
static void target(const unsigned char colors[][3], int count, double phase, double out[3]) {
    double x = phase - floor(phase), f; int a, b, c;
    x *= count; a = (int)x % count; b = (a + 1) % count; f = x - floor(x);
    f = f < .35 ? 0 : f > .65 ? 1 : (f - .35) / .3; f = f * f * (3 - 2 * f);
    for (c = 0; c < 3; ++c) out[c] = colors[a][c] + (colors[b][c] - colors[a][c]) * f;
}
static void show(void) {
    static float led[MAX_LEDS][3]; static unsigned char packet[4 + CHUNK * 3];
    unsigned char colors[AIRTIZEN_WLED_COLORS][3]; light target_light; struct sockaddr_in to;
    double phase = 0, last = seconds(), asked = 0; int fd, count, brightness, picked, i, c, on = 1, first = 1;
    static char state[2048];
    pthread_mutex_lock(&g_lock); picked = g_light; target_light = g_lights[picked < g_light_count ? picked : 0]; pthread_mutex_unlock(&g_lock);
    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) return;
    memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(REALTIME_PORT); to.sin_addr = target_light.address;
    for (;;) {
        double t = seconds(), dt = t - last, step; int mode, changed;
        last = t; if (dt < 0 || dt > 1) dt = FRAME_MS / 1000.0;
        pthread_mutex_lock(&g_lock);
        mode = g_mode; count = g_count; brightness = g_brightness; changed = g_light != picked; memcpy(colors, g_colors, sizeof(colors));
        pthread_mutex_unlock(&g_lock);
        if (mode != 2 || changed) break;
        /* Switched off in WLED: leave it off. Also notices a light that went away. */
        if (t - asked > 4 || t < asked) {
            asked = t;
            if (http_get(target_light.address, "/json/state", state, sizeof(state))) { pthread_mutex_lock(&g_lock); g_light_count = 0; g_state = "none"; pthread_mutex_unlock(&g_lock); break; }
            on = strstr(state, "\"on\":true") != NULL;
        }
        if (!on) { set_state("off"); first = 1; }
        else {
            if (first) { set_state("showing"); first = 0; for (i = 0; i < target_light.leds; ++i) led[i][0] = led[i][1] = led[i][2] = 0; }
            phase += dt / 45.0; step = 1 - exp(-dt / 0.7);
            for (i = 0; i < target_light.leds; i += CHUNK) {
                int n = target_light.leds - i < CHUNK ? target_light.leds - i : CHUNK, k;
                packet[0] = 4; packet[1] = HOLD_S; packet[2] = (unsigned char)(i >> 8); packet[3] = (unsigned char)i; /* DNRGB */
                for (k = 0; k < n; ++k) {
                    double want[3];
                    target((const unsigned char (*)[3])colors, count, phase + (double)(i + k) / target_light.leds, want);
                    for (c = 0; c < 3; ++c) {
                        led[i + k][c] += (float)((want[c] * brightness / 100.0 - led[i + k][c]) * step);
                        packet[4 + k * 3 + c] = (unsigned char)(led[i + k][c] < 0 ? 0 : led[i + k][c] > 255 ? 255 : led[i + k][c] + .5f);
                    }
                }
                (void)sendto(fd, packet, (size_t)(4 + n * 3), 0, (struct sockaddr *)&to, sizeof(to));
            }
        }
        usleep(FRAME_MS * 1000);
    }
    close(fd);
}
static void *worker(void *unused) {
    int count, reported = -1; char note[96];
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        while (!g_mode) { g_state = "idle"; pthread_cond_wait(&g_wake, &g_lock); }
        count = g_light_count; if (!count) g_state = "searching";
        pthread_mutex_unlock(&g_lock);
        if (!count) count = search();
        if (count != reported) { snprintf(note, sizeof(note), "WLED: %d light(s) found", count); airtizen_core_note(note); reported = count; }
        if (!count) { int i; set_state("none"); for (i = 0; i < 50 && mode_now(); ++i) usleep(200000); continue; }
        if (mode_now() == 2) show();
        else if (mode_now()) { set_state("ready"); usleep(200000); }
    }
    return NULL;
}
