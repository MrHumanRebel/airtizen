#include "airtizen_govee.h"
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
#include <time.h>
#include <unistd.h>

#ifndef GOVEE_GROUP
#define GOVEE_GROUP "239.255.255.250"
#endif
#define SCAN_PORT 4001
#define REPLY_PORT 4002
#define LIGHT_PORT 4003
#define ZONES 10
#define LIGHTS 8
#define FRAME_MS 80
#define ASLEEP_S 3 /* a longer gap means the TV suspended the app */

void airtizen_core_note(const char *message);
int airtizen_mdns_address(struct in_addr *out);

typedef struct { struct in_addr address; char model[16]; } light;
typedef struct { int seen, on, r, g, b, kelvin; } light_status;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static int g_started, g_mode, g_brightness = 100, g_light, g_count, g_light_count;
static unsigned char g_colors[AIRTIZEN_GOVEE_COLORS][3];
static light g_lights[LIGHTS];
static const char *g_state = "idle";

static void *worker(void *unused);

int airtizen_govee_set(const char *csv) {
    int mode, brightness, which, used = 0, count = 0; unsigned char colors[AIRTIZEN_GOVEE_COLORS][3];
    if (!csv || sscanf(csv, "%1d,%3d,%1d%n", &mode, &brightness, &which, &used) != 3 || mode < 0 || mode > 2 ||
        brightness < 5 || brightness > 100 || which < 0 || which >= LIGHTS) return -1;
    for (csv += used; *csv; csv += 7) {
        unsigned r, g, b; int i;
        if (*csv != ',' || count == AIRTIZEN_GOVEE_COLORS) return -1;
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
void airtizen_govee_json(char *out, size_t capacity) {
    int which;
    pthread_mutex_lock(&g_lock);
    which = g_light < g_light_count ? g_light : 0;
    snprintf(out, capacity, "{\"ok\":true,\"state\":\"%s\",\"lights\":%d,\"light\":%d,\"model\":\"%s\"}", g_state, g_light_count, which, g_light_count ? g_lights[which].model : "");
    pthread_mutex_unlock(&g_lock);
}

/* ---- wire format ---- */
static double seconds(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static void send_to(int fd, struct in_addr address, int port, const char *text) {
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons((unsigned short)port); to.sin_addr = address;
    (void)sendto(fd, text, strlen(text), 0, (struct sockaddr *)&to, sizeof(to));
}
/* BB, length, command, data, XOR of all; base64 in a "razer" message. */
static void send_segments(int fd, struct in_addr address, int command, const unsigned char *data, size_t size) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned char raw[5 + 2 + ZONES * 3 + 2]; char text[160]; size_t n = 0, i, used; unsigned char check = 0;
    raw[n++] = 0xBB; raw[n++] = (unsigned char)(size >> 8); raw[n++] = (unsigned char)size; raw[n++] = (unsigned char)command;
    memcpy(raw + n, data, size); n += size;
    for (i = 0; i < n; ++i) check ^= raw[i];
    raw[n++] = check;
    used = (size_t)snprintf(text, sizeof(text), "{\"msg\":{\"cmd\":\"razer\",\"data\":{\"pt\":\"");
    for (i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)raw[i] << 16 | (i + 1 < n ? (uint32_t)raw[i + 1] << 8 : 0) | (i + 2 < n ? raw[i + 2] : 0);
        text[used++] = digits[v >> 18 & 63]; text[used++] = digits[v >> 12 & 63];
        text[used++] = i + 1 < n ? digits[v >> 6 & 63] : '='; text[used++] = i + 2 < n ? digits[v & 63] : '=';
    }
    snprintf(text + used, sizeof(text) - used, "\"}}}");
    send_to(fd, address, LIGHT_PORT, text);
}
static void segments_mode(int fd, struct in_addr address, int on) { unsigned char v = (unsigned char)on; send_segments(fd, address, 0xB1, &v, 1); }
static int number(const char *json, const char *key, int fallback) {
    const char *p = strstr(json, key);
    if (!p) return fallback;
    p += strlen(key); while (*p == ' ' || *p == ':') ++p;
    return (*p >= '0' && *p <= '9') ? atoi(p) : fallback;
}
/* One datagram, if any arrives in time. Returns 1 scan reply, 2 status, 0 none. */
static int receive(int fd, int wait_ms, struct in_addr *from, char model[16], light_status *status) {
    char text[1024]; fd_set fds; struct timeval timeout; struct sockaddr_in peer; socklen_t length = sizeof(peer); ssize_t n; const char *p;
    timeout.tv_sec = wait_ms / 1000; timeout.tv_usec = wait_ms % 1000 * 1000;
    FD_ZERO(&fds); FD_SET(fd, &fds);
    if (select(fd + 1, &fds, NULL, NULL, &timeout) <= 0) return 0;
    n = recvfrom(fd, text, sizeof(text) - 1, 0, (struct sockaddr *)&peer, &length);
    if (n <= 0) return 0;
    text[n] = 0; *from = peer.sin_addr;
    if (strstr(text, "\"devStatus\"")) {
        const char *color = strstr(text, "\"color\"");
        status->seen = 1; status->on = number(text, "\"onOff\"", 1); status->kelvin = number(text, "\"colorTemInKelvin\"", 0);
        status->r = color ? number(color, "\"r\"", 0) : 0; status->g = color ? number(color, "\"g\"", 0) : 0; status->b = color ? number(color, "\"b\"", 0) : 0;
        return 2;
    }
    if (strstr(text, "\"scan\"") && (p = strstr(text, "\"sku\""))) {
        size_t i = 0;
        p = strchr(p + 5, '"');
        for (; p && i < 15 && ((p[i + 1] >= '0' && p[i + 1] <= '9') || (p[i + 1] >= 'A' && p[i + 1] <= 'Z')); ++i) model[i] = p[i + 1];
        model[i] = 0; return 1;
    }
    return 0;
}
static void remember(struct in_addr address, const char *model) {
    int i;
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_light_count && g_lights[i].address.s_addr != address.s_addr; ++i) {}
    if (i < LIGHTS) {
        if (i == g_light_count) {
            /* Kept in address order, so an index means the same light next time. */
            for (; i > 0 && ntohl(g_lights[i - 1].address.s_addr) > ntohl(address.s_addr); --i) g_lights[i] = g_lights[i - 1];
            ++g_light_count; g_lights[i].model[0] = 0;
        }
        g_lights[i].address = address;
        if (model[0]) snprintf(g_lights[i].model, sizeof(g_lights[i].model), "%s", model);
        else if (!g_lights[i].model[0]) snprintf(g_lights[i].model, sizeof(g_lights[i].model), "Govee");
    }
    pthread_mutex_unlock(&g_lock);
}
static void set_state(const char *state) { pthread_mutex_lock(&g_lock); g_state = state; pthread_mutex_unlock(&g_lock); }
static int mode_now(void) { int v; pthread_mutex_lock(&g_lock); v = g_mode; pthread_mutex_unlock(&g_lock); return v; }

/* Multicast scan; when nothing answers, ask every address of the TV's /24 for
 * its status (some routers do not forward multicast to Wi-Fi). */
static int search(int fd) {
    struct in_addr group, own, from; char model[16] = ""; light_status status; int round, count; double until;
    memset(&status, 0, sizeof(status));
    inet_pton(AF_INET, GOVEE_GROUP, &group);
    for (round = 0; round < 3 && mode_now(); ++round) {
        if (round < 2) send_to(fd, group, SCAN_PORT, "{\"msg\":{\"cmd\":\"scan\",\"data\":{\"account_topic\":\"reserve\"}}}");
        else if (!airtizen_mdns_address(&own)) {
            uint32_t base = ntohl(own.s_addr) & 0xffffff00u, host;
            for (host = 1; host < 255; ++host) {
                struct in_addr to; to.s_addr = htonl(base | host);
                if (to.s_addr != own.s_addr) send_to(fd, to, LIGHT_PORT, "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{}}}");
                if (host % 32 == 0) usleep(20000);
            }
        }
        for (until = seconds() + 1.2; seconds() < until; ) {
            int kind = receive(fd, 200, &from, model, &status);
            if (kind == 1) remember(from, model); else if (kind == 2) remember(from, "");
        }
        pthread_mutex_lock(&g_lock); count = g_light_count; pthread_mutex_unlock(&g_lock);
        if (count) return count;
    }
    return 0;
}

/* ---- picture: the album's colours spread over the strip, drifting slowly ---- */
static void target_zone(const unsigned char colors[][3], int count, double phase, double out[3]) {
    double x = phase - floor(phase), f; int a, b, c;
    x *= count; a = (int)x % count; b = (a + 1) % count; f = x - floor(x);
    f = f < .35 ? 0 : f > .65 ? 1 : (f - .35) / .3; f = f * f * (3 - 2 * f); /* each colour holds, then blends */
    for (c = 0; c < 3; ++c) out[c] = colors[a][c] + (colors[b][c] - colors[a][c]) * f;
}
static void show(int fd) {
    unsigned char colors[AIRTIZEN_GOVEE_COLORS][3]; double zone[ZONES][3], phase = 0, last, asked = 0, heard, step;
    light target; light_status before, now; int count, brightness, i, c, picked, state_on = 0; char model[16] = ""; struct in_addr from;
    pthread_mutex_lock(&g_lock); picked = g_light; target = g_lights[picked < g_light_count ? picked : 0]; pthread_mutex_unlock(&g_lock);
    memset(&before, 0, sizeof(before)); memset(&now, 0, sizeof(now));
    /* What the light shows now comes back afterwards. */
    for (i = 0; i < 4 && !before.seen; ++i) {
        send_to(fd, target.address, LIGHT_PORT, "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{}}}");
        while (!before.seen && receive(fd, 400, &from, model, &now)) if (now.seen && from.s_addr == target.address.s_addr) before = now;
    }
    if (!before.seen) {
        pthread_mutex_lock(&g_lock); g_light_count = 0; g_state = "none"; pthread_mutex_unlock(&g_lock); return;
    }
    for (i = 0; i < ZONES; ++i) { zone[i][0] = before.r; zone[i][1] = before.g; zone[i][2] = before.b; }
    now = before; last = heard = seconds();
    for (;;) {
        unsigned char data[2 + ZONES * 3]; double t = seconds(), dt = t - last; int mode, changed, slept = dt < 0 || dt > ASLEEP_S;
        last = t; if (dt < 0 || dt > 1) dt = FRAME_MS / 1000.0;
        pthread_mutex_lock(&g_lock);
        mode = g_mode; count = g_count; brightness = g_brightness; changed = g_light != picked; memcpy(colors, g_colors, sizeof(colors));
        pthread_mutex_unlock(&g_lock);
        if (mode != 2 || changed || slept) break;
        if (t - asked > 3 || t < asked) { asked = t; send_to(fd, target.address, LIGHT_PORT, "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{}}}"); }
        /* Switched off by the user: leave it off until it is switched on again. */
        if (!now.on) {
            if (state_on) { segments_mode(fd, target.address, 0); state_on = 0; }
            set_state("off");
        } else {
            if (!state_on) { segments_mode(fd, target.address, 1); state_on = 1; set_state("showing"); }
            phase += dt / 45.0;
            step = 1 - exp(-dt / 0.7);
            data[0] = 0; data[1] = ZONES;
            for (i = 0; i < ZONES; ++i) {
                double want[3];
                target_zone((const unsigned char (*)[3])colors, count, phase + (double)i / ZONES, want);
                for (c = 0; c < 3; ++c) {
                    zone[i][c] += (want[c] * brightness / 100.0 - zone[i][c]) * step;
                    data[2 + i * 3 + c] = (unsigned char)(zone[i][c] < 0 ? 0 : zone[i][c] > 255 ? 255 : zone[i][c] + .5);
                }
            }
            send_segments(fd, target.address, 0xB0, data, sizeof(data));
        }
        for (;;) {
            int left = FRAME_MS - (int)((seconds() - t) * 1000);
            if (left <= 0 || left > FRAME_MS) break;
            if (receive(fd, left, &from, model, &now) == 2 && from.s_addr == target.address.s_addr) heard = seconds();
        }
        if (seconds() - heard > 15) { /* unplugged, or a new address */
            pthread_mutex_lock(&g_lock); g_light_count = 0; g_state = "none"; pthread_mutex_unlock(&g_lock); return;
        }
    }
    if (state_on) {
        char text[160];
        segments_mode(fd, target.address, 0); usleep(150000);
        if (before.kelvin || before.r || before.g || before.b) {
            snprintf(text, sizeof(text), "{\"msg\":{\"cmd\":\"colorwc\",\"data\":{\"color\":{\"r\":%d,\"g\":%d,\"b\":%d},\"colorTemInKelvin\":%d}}}", before.r, before.g, before.b, before.kelvin);
            send_to(fd, target.address, LIGHT_PORT, text);
        }
    }
}
static int open_socket(void) {
    struct sockaddr_in any; unsigned int ttl = 2; int yes = 1, fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    /* Shared with other light apps on the TV: replies reach whichever opened it
     * last, even if the other one was suspended before it could close. */
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&any, 0, sizeof(any)); any.sin_family = AF_INET; any.sin_port = htons(REPLY_PORT); any.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&any, sizeof(any))) { close(fd); return -1; }
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    return fd;
}
static void *worker(void *unused) {
    int fd = -1, count, reported = -1; char note[96];
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        while (!g_mode) { g_state = "idle"; pthread_cond_wait(&g_wake, &g_lock); }
        count = g_light_count; if (!count) g_state = "searching";
        pthread_mutex_unlock(&g_lock);
        if (fd < 0 && (fd = open_socket()) < 0) {
            snprintf(note, sizeof(note), "Govee: UDP port %d unavailable errno=%d", REPLY_PORT, errno);
            if (reported != -2) airtizen_core_note(note);
            reported = -2; set_state("none"); sleep(1); continue;
        }
        if (!count) count = search(fd);
        if (count != reported) { snprintf(note, sizeof(note), "Govee: %d light(s) found", count); airtizen_core_note(note); reported = count; }
        if (!count) {
            int i;
            set_state("none");
            close(fd); fd = -1;
            for (i = 0; i < 50 && mode_now(); ++i) usleep(200000);
            continue;
        }
        if (mode_now() == 2) show(fd);
        else if (mode_now()) set_state("ready");
        /* Kept open only while in use: another light app may need the port, and
         * after a suspension the old socket no longer gets the replies. */
        close(fd); fd = -1;
        if (mode_now() == 1) usleep(200000);
    }
    return NULL;
}
