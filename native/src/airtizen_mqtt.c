#include "airtizen_mqtt.h"
#include "airtizen_core.h"
#include "airtizen_dacp.h"
#include "airtizen_mdns.h"
#include "airtizen_metadata.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define KEEPALIVE 60
#define PACKET 4096

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static int g_started, g_on, g_port = 1883;
static unsigned g_settings; /* bumps on every change: the worker reconnects */
static char g_host[16], g_user[65], g_pass[65], g_base[49] = "airtizen", g_error[96], g_command[16];
static const char *g_state = "off";

static void set_state(const char *state, const char *error) {
    pthread_mutex_lock(&g_lock); g_state = state; snprintf(g_error, sizeof(g_error), "%s", error ? error : ""); pthread_mutex_unlock(&g_lock);
    if (error && error[0]) { char note[140]; snprintf(note, sizeof(note), "MQTT: %s", error); airtizen_core_note(note); }
}
static int current(unsigned settings) { int on; pthread_mutex_lock(&g_lock); on = g_on && g_settings == settings; pthread_mutex_unlock(&g_lock); return on; }

/* ---------- packets ---------- */
typedef struct { unsigned char data[PACKET]; size_t size; } packet;
static void put_byte(packet *p, unsigned v) { if (p->size < PACKET) p->data[p->size++] = (unsigned char)v; }
static void put_string(packet *p, const char *s, size_t n) {
    put_byte(p, (unsigned)(n >> 8)); put_byte(p, (unsigned)(n & 255));
    if (p->size + n <= PACKET) { memcpy(p->data + p->size, s, n); p->size += n; } else p->size = PACKET;
}
/* type byte, remaining length (variable, up to 4 bytes), then the body. */
static int send_packet(int fd, unsigned type, const packet *body) {
    unsigned char head[5]; size_t n = 1, left = body->size, done = 0;
    if (body->size >= PACKET) return -1;
    head[0] = (unsigned char)type;
    do { unsigned char b = (unsigned char)(left & 127); left >>= 7; if (left) b |= 128; head[n++] = b; } while (left);
    if (send(fd, head, n, 0) != (ssize_t)n) return -1;
    while (done < body->size) { ssize_t k = send(fd, body->data + done, body->size - done, 0); if (k <= 0) return -1; done += (size_t)k; }
    return 0;
}
static int publish(int fd, const char *topic, const char *payload, int retain) {
    packet p; size_t n = strlen(payload);
    p.size = 0; put_string(&p, topic, strlen(topic));
    if (p.size + n > PACKET - 1) return -1;
    memcpy(p.data + p.size, payload, n); p.size += n;
    return send_packet(fd, retain ? 0x31 : 0x30, &p);
}
static void escape(char *out, size_t capacity, const char *in) {
    size_t o = 0;
    for (; *in && o + 7 < capacity; ++in) {
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 32) o += (size_t)snprintf(out + o, capacity - o, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o] = 0;
}

/* ---------- Home Assistant discovery ---------- */
static int announce(int fd, const char *base, const char *id) {
    static const char *sensors[][3] = { { "status", "Status", "mdi:cast-audio" }, { "title", "Title", "mdi:music" }, { "artist", "Artist", "mdi:account-music" },
        { "album", "Album", "mdi:album" }, { "sender", "Sender", "mdi:cellphone" }, { "codec", "Codec", "mdi:waveform" } };
    static const char *buttons[][3] = { { "playpause", "Play or pause", "mdi:play-pause" }, { "nextitem", "Next", "mdi:skip-next" }, { "previtem", "Previous", "mdi:skip-previous" } };
    char name[96], safe[200], device[400], topic[160], json[1200]; unsigned i;
    airtizen_mdns_identity(name, sizeof(name), safe, sizeof(safe));
    escape(safe, sizeof(safe), name[0] ? name : "AirTizen");
    snprintf(device, sizeof(device), "\"device\":{\"identifiers\":[\"airtizen_%s\"],\"name\":\"%s\",\"manufacturer\":\"AirTizen\",\"model\":\"AirPlay receiver for Samsung Tizen TVs\"},"
        "\"availability_topic\":\"%s/availability\"", id, safe, base);
    for (i = 0; i < sizeof(sensors) / sizeof(*sensors); ++i) {
        snprintf(topic, sizeof(topic), "homeassistant/sensor/airtizen_%s/%s/config", id, sensors[i][0]);
        snprintf(json, sizeof(json), "{\"name\":\"%s\",\"unique_id\":\"airtizen_%s_%s\",\"state_topic\":\"%s/%s\",\"icon\":\"%s\",%s}",
            sensors[i][1], id, sensors[i][0], base, sensors[i][0], sensors[i][2], device);
        if (publish(fd, topic, json, 1)) return -1;
    }
    for (i = 0; i < sizeof(buttons) / sizeof(*buttons); ++i) {
        snprintf(topic, sizeof(topic), "homeassistant/button/airtizen_%s/%s/config", id, buttons[i][0]);
        snprintf(json, sizeof(json), "{\"name\":\"%s\",\"unique_id\":\"airtizen_%s_%s\",\"command_topic\":\"%s/command\",\"payload_press\":\"%s\",\"icon\":\"%s\",%s}",
            buttons[i][1], id, buttons[i][0], base, buttons[i][0], buttons[i][2], device);
        if (publish(fd, topic, json, 1)) return -1;
    }
    return 0;
}

/* What plays now, as the retained values under <base>/: sent only when one changes. */
typedef struct { char value[6][256]; } shown;
static int report(int fd, const char *base, shown *last) {
    static const char *names[6] = { "status", "title", "artist", "album", "sender", "codec" };
    airtizen_core_state s; airtizen_metadata_state m; char now[6][256], topic[96]; int i, playing;
    airtizen_core_snapshot(&s); airtizen_metadata_snapshot(&m);
    playing = s.connected && !strcmp(s.audio, "playing");
    snprintf(now[0], sizeof(now[0]), "%s", !s.connected ? "idle" : playing ? "playing" : "paused");
    snprintf(now[1], sizeof(now[1]), "%s", s.connected ? m.title : "");
    snprintf(now[2], sizeof(now[2]), "%s", s.connected ? m.artist : "");
    snprintf(now[3], sizeof(now[3]), "%s", s.connected ? m.album : "");
    snprintf(now[4], sizeof(now[4]), "%s", s.connected ? s.device : "");
    snprintf(now[5], sizeof(now[5]), "%s", s.connected ? s.codec : "");
    for (i = 0; i < 6; ++i) {
        if (!strcmp(now[i], last->value[i])) continue;
        snprintf(topic, sizeof(topic), "%s/%s", base, names[i]);
        if (publish(fd, topic, now[i], 1)) return -1;
        memcpy(last->value[i], now[i], sizeof(now[i]));
    }
    return 0;
}

/* A PUBLISH from the broker: a command for the sender, or Home Assistant coming back. */
static void incoming(int fd, const unsigned char *body, size_t size, unsigned type, const char *base, const char *id, shown *last) {
    char topic[128], payload[32], want[96]; size_t tl, at, n;
    if (size < 2) return;
    tl = (size_t)body[0] << 8 | body[1]; at = 2 + tl + ((type & 6) ? 2 : 0);
    if (tl >= sizeof(topic) || at > size) return;
    memcpy(topic, body + 2, tl); topic[tl] = 0;
    n = size - at; if (n >= sizeof(payload)) return;
    memcpy(payload, body + at, n); payload[n] = 0;
    snprintf(want, sizeof(want), "%s/command", base);
    if (!strcmp(topic, want)) {
        /* "next"/"previous" as well as the DACP names, for hand-written automations */
        const char *command = !strcmp(payload, "next") ? "nextitem" : !strcmp(payload, "previous") ? "previtem" : payload;
        int ok = !airtizen_dacp_command(command);
        pthread_mutex_lock(&g_lock); snprintf(g_command, sizeof(g_command), "%s", ok ? command : "rejected"); pthread_mutex_unlock(&g_lock);
    } else if (!strcmp(topic, "homeassistant/status") && !strcmp(payload, "online")) {
        announce(fd, base, id); memset(last, 0, sizeof(*last)); /* a restarted Home Assistant needs the retained state again */
    }
}

static int connect_to(const char *host, int port, unsigned settings) {
    struct sockaddr_in a; int fd = socket(AF_INET, SOCK_STREAM, 0), flags, k;
    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); inet_pton(AF_INET, host, &a.sin_addr);
    flags = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) { close(fd); return -1; }
    for (k = 0; k < 50 && current(settings); ++k) {
        fd_set w; struct timeval wait = { 0, 100000 }; int error = 0; socklen_t len = sizeof(error);
        FD_ZERO(&w); FD_SET(fd, &w);
        if (select(fd + 1, NULL, &w, NULL, &wait) != 1) continue;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
        if (error) break;
        fcntl(fd, F_SETFL, flags);
        return fd;
    }
    close(fd); return -1;
}

static void session(int fd, unsigned settings, const char *base, const char *user, const char *pass) {
    static unsigned char buffer[PACKET * 2];
    char name[96], id[32], client[48], will[96]; packet p; size_t have = 0; shown last; time_t ping = time(NULL), tick = 0; int subscribed = 0;
    airtizen_mdns_identity(name, sizeof(name), id, sizeof(id));
    if (!id[0]) snprintf(id, sizeof(id), "tv");
    snprintf(client, sizeof(client), "airtizen-%s", id); snprintf(will, sizeof(will), "%s/availability", base);
    /* CONNECT: clean session, will "offline" retained, keep-alive 60 s. */
    p.size = 0; put_string(&p, "MQTT", 4); put_byte(&p, 4);
    put_byte(&p, 0x02 | 0x04 | 0x20 | (user[0] ? 0x80 : 0) | (user[0] && pass[0] ? 0x40 : 0)); put_byte(&p, 0); put_byte(&p, KEEPALIVE);
    put_string(&p, client, strlen(client)); put_string(&p, will, strlen(will)); put_string(&p, "offline", 7);
    if (user[0]) put_string(&p, user, strlen(user));
    if (user[0] && pass[0]) put_string(&p, pass, strlen(pass));
    if (send_packet(fd, 0x10, &p)) { set_state("error", "broker closed the connection"); return; }
    memset(&last, 0, sizeof(last));
    while (current(settings)) {
        fd_set r; struct timeval wait = { 0, 250000 }; ssize_t n; time_t now = time(NULL);
        FD_ZERO(&r); FD_SET(fd, &r);
        if (select(fd + 1, &r, NULL, NULL, &wait) > 0) {
            if ((n = recv(fd, buffer + have, sizeof(buffer) - have, 0)) <= 0) { set_state("error", "broker closed the connection"); return; }
            have += (size_t)n;
            for (;;) {
                size_t length = 0, at = 1; unsigned shift = 0;
                while (at < have && at < 5) { length |= (size_t)(buffer[at] & 127) << shift; shift += 7; if (!(buffer[at++] & 128)) break; }
                if (at >= have && !(at > 1 && !(buffer[at - 1] & 128))) break;
                if (length > sizeof(buffer) - 5) { set_state("error", "packet too large"); return; }
                if (have < at + length) break;
                if ((buffer[0] >> 4) == 2) { /* CONNACK */
                    static const char *refused[] = { "", "protocol version refused", "client id refused", "broker unavailable", "wrong user name or password", "not authorized" };
                    if (length < 2 || buffer[at + 1]) { set_state("error", length >= 2 && buffer[at + 1] < 6 ? refused[buffer[at + 1]] : "connection refused"); return; }
                    if (publish(fd, will, "online", 1) || announce(fd, base, id)) { set_state("error", "broker closed the connection"); return; }
                    p.size = 0; put_byte(&p, 0); put_byte(&p, 1);
                    { char topic[96]; snprintf(topic, sizeof(topic), "%s/command", base); put_string(&p, topic, strlen(topic)); put_byte(&p, 0); }
                    put_string(&p, "homeassistant/status", 20); put_byte(&p, 0);
                    if (send_packet(fd, 0x82, &p)) { set_state("error", "broker closed the connection"); return; }
                    subscribed = 1; set_state("connected", NULL);
                } else if ((buffer[0] >> 4) == 3) incoming(fd, buffer + at, length, buffer[0], base, id, &last);
                memmove(buffer, buffer + at + length, have - at - length); have -= at + length;
                if (!have) break;
            }
        }
        if (subscribed && now != tick) { tick = now; if (report(fd, base, &last)) { set_state("error", "broker closed the connection"); return; } }
        if (now - ping >= KEEPALIVE / 2) { p.size = 0; if (send_packet(fd, 0xC0, &p)) { set_state("error", "broker closed the connection"); return; } ping = now; }
    }
    /* Switched off or changed: say so before leaving (a clean DISCONNECT skips the will). */
    publish(fd, will, "offline", 1);
    p.size = 0; send_packet(fd, 0xE0, &p);
}

static void *worker(void *unused) {
    (void)unused;
    for (;;) {
        unsigned settings; char host[16], user[65], pass[65], base[49]; int port, fd;
        pthread_mutex_lock(&g_lock);
        while (!g_on) { g_state = "off"; pthread_cond_wait(&g_wake, &g_lock); }
        settings = g_settings; port = g_port;
        memcpy(host, g_host, sizeof(host)); memcpy(user, g_user, sizeof(user)); memcpy(pass, g_pass, sizeof(pass)); memcpy(base, g_base, sizeof(base));
        pthread_mutex_unlock(&g_lock);
        set_state("connecting", NULL);
        if ((fd = connect_to(host, port, settings)) >= 0) { session(fd, settings, base, user, pass); close(fd); }
        else if (current(settings)) set_state("error", "broker not reachable");
        memset(pass, 0, sizeof(pass));
        /* Retry after 5 s unless switched off or changed. */
        pthread_mutex_lock(&g_lock);
        if (g_on && g_settings == settings) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 5; pthread_cond_timedwait(&g_wake, &g_lock, &t); }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* One line of at most max bytes, printable ASCII; *at moves past its newline. */
static int line(const char *in, size_t size, size_t *at, char *out, size_t max) {
    size_t n = 0;
    while (*at < size && in[*at] != '\n') {
        unsigned char c = (unsigned char)in[(*at)++];
        if (c < 32 || c > 126 || n + 1 >= max) return -1;
        out[n++] = (char)c;
    }
    if (*at < size) ++*at;
    out[n] = 0;
    return 0;
}
int airtizen_mqtt_set(const char *settings, size_t size) {
    char on[2], host[16], port[6], user[65], pass[65], base[49]; size_t at = 0; struct in_addr a; long number; char *end; const char *c; int changed;
    { size_t k, lines = 0; if (!settings) return -1; for (k = 0; k < size; ++k) lines += settings[k] == '\n'; if (lines != 5) return -1; }
    if (line(settings, size, &at, on, sizeof(on)) || (on[0] != '0' && on[0] != '1') ||
        line(settings, size, &at, host, sizeof(host)) || line(settings, size, &at, port, sizeof(port)) ||
        line(settings, size, &at, user, sizeof(user)) || line(settings, size, &at, pass, sizeof(pass)) ||
        line(settings, size, &at, base, sizeof(base)) || at != size) return -1;
    if (on[0] == '1' && inet_pton(AF_INET, host, &a) != 1) return -1;
    number = port[0] ? strtol(port, &end, 10) : 1883;
    if ((port[0] && *end) || number <= 0 || number > 65535) return -1;
    if (!base[0]) snprintf(base, sizeof(base), "airtizen");
    for (c = base; *c; ++c) if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-' || *c == '/')) return -1;
    if (base[0] == '/' || base[strlen(base) - 1] == '/') return -1;
    pthread_mutex_lock(&g_lock);
    changed = g_on != (on[0] == '1') || strcmp(g_host, host) || g_port != (int)number || strcmp(g_user, user) || strcmp(g_pass, pass) || strcmp(g_base, base);
    if (changed) {
        g_on = on[0] == '1'; g_port = (int)number;
        snprintf(g_host, sizeof(g_host), "%s", host); snprintf(g_user, sizeof(g_user), "%s", user); snprintf(g_pass, sizeof(g_pass), "%s", pass); snprintf(g_base, sizeof(g_base), "%s", base);
        ++g_settings; g_error[0] = 0; g_command[0] = 0;
        if (g_on && !g_started) {
            pthread_t thread;
            if (pthread_create(&thread, NULL, worker, NULL)) { g_on = 0; pthread_mutex_unlock(&g_lock); return -1; }
            pthread_detach(thread); g_started = 1;
        }
        pthread_cond_broadcast(&g_wake);
    }
    pthread_mutex_unlock(&g_lock);
    memset(pass, 0, sizeof(pass));
    return 0;
}
void airtizen_mqtt_json(char *out, size_t capacity) {
    char error[200];
    pthread_mutex_lock(&g_lock);
    escape(error, sizeof(error), g_error);
    snprintf(out, capacity, "{\"ok\":true,\"state\":\"%s\",\"broker\":\"%s%s%d\",\"base\":\"%s\",\"error\":\"%s\",\"command\":\"%s\"}",
        g_on ? g_state : "off", g_host, g_host[0] ? ":" : "", g_host[0] ? g_port : 0, g_base, error, g_command);
    pthread_mutex_unlock(&g_lock);
}
