#include "airtizen_dacp.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

void airtizen_core_note(const char *message);
int airtizen_mdns_send_query(const unsigned char *packet, size_t size);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static pthread_t g_worker;
static int g_worker_started;
static char g_id[17], g_remote[16], g_command[16];
static struct in_addr g_address;
static unsigned short g_port;
static int g_valid;
static unsigned g_session, g_sent;
static void queue_locked(const char *command);

static int hex_id(const char *value) {
    size_t i, n = value ? strlen(value) : 0;
    if (!n || n > 16) return 0;
    for (i = 0; i < n; ++i) if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'A' && value[i] <= 'F') || (value[i] >= 'a' && value[i] <= 'f'))) return 0;
    return 1;
}
static int digits(const char *value) {
    size_t i, n = value ? strlen(value) : 0;
    if (!n || n > 15) return 0;
    for (i = 0; i < n; ++i) if (value[i] < '0' || value[i] > '9') return 0;
    return 1;
}
void airtizen_dacp_session(const char *dacp_id, const char *active_remote, const unsigned char *remote, int length) {
    struct in_addr address;
    static const unsigned char mapped[12] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff};
    if (!hex_id(dacp_id) || !digits(active_remote) || !remote) return;
    if (length == 4) memcpy(&address, remote, 4);
    else if (length == 16 && !memcmp(remote, mapped, 12)) memcpy(&address, remote + 12, 4);
    else return; /* IPv6-only senders: no remote control */
    pthread_mutex_lock(&g_lock);
    if (!g_valid || strcasecmp(g_id, dacp_id) || g_address.s_addr != address.s_addr) g_port = 0;
    snprintf(g_id, sizeof(g_id), "%s", dacp_id);
    snprintf(g_remote, sizeof(g_remote), "%s", active_remote);
    { int fresh = !g_valid || !g_port; g_address = address; g_valid = 1; ++g_session;
      /* Look the service up now, so the controls appear only if it exists. */
      if (fresh) queue_locked("resolve");
      pthread_mutex_unlock(&g_lock); }
}
void airtizen_dacp_clear(void) {
    pthread_mutex_lock(&g_lock); g_valid = 0; g_port = 0; g_command[0] = 0; ++g_session; pthread_mutex_unlock(&g_lock);
}
/* Shown to the user only when the sender's DACP service was found: modern
 * iOS senders send a DACP-ID but no longer offer the service. */
int airtizen_dacp_available(void) { int v; pthread_mutex_lock(&g_lock); v = g_valid && g_port; pthread_mutex_unlock(&g_lock); return v; }
unsigned airtizen_dacp_sent(void) { unsigned v; pthread_mutex_lock(&g_lock); v = g_sent; pthread_mutex_unlock(&g_lock); return v; }
void airtizen_dacp_found(const char *dacp_id, unsigned short port) {
    pthread_mutex_lock(&g_lock);
    if (g_valid && port && !strcasecmp(g_id, dacp_id)) { g_port = port; pthread_cond_broadcast(&g_wake); }
    pthread_mutex_unlock(&g_lock);
}

/* ---- mDNS: SRV for iTunes_Ctrl_<id>._dacp._tcp.local ---- */
static int read_name(const unsigned char *p, size_t size, size_t *pos, char *out, size_t cap) {
    size_t cursor = *pos, used = 0, resume = 0; unsigned jumps = 0;
    while (cursor < size) {
        unsigned label = p[cursor++];
        if (!label) { *pos = resume ? resume : cursor; out[used] = 0; return 0; }
        if ((label & 0xc0) == 0xc0) {
            if (cursor >= size || ++jumps > 8) return -1;
            if (!resume) resume = cursor + 1;
            cursor = ((size_t)(label & 0x3f) << 8) | p[cursor]; continue;
        }
        if (label > 63 || cursor + label > size || used + label + 2 > cap) return -1;
        if (used) out[used++] = '.';
        memcpy(out + used, p + cursor, label); used += label; cursor += label;
    }
    return -1;
}
void airtizen_dacp_mdns_response(const unsigned char *p, size_t size) {
    size_t pos = 12; unsigned questions, records, i; char name[256], id[17];
    if (size < 12 || !(p[2] & 0x80)) return;
    pthread_mutex_lock(&g_lock); i = (unsigned)g_valid; snprintf(id, sizeof(id), "%s", g_id); pthread_mutex_unlock(&g_lock);
    if (!i) return;
    questions = ((unsigned)p[4] << 8) | p[5];
    records = (((unsigned)p[6] << 8) | p[7]) + (((unsigned)p[8] << 8) | p[9]) + (((unsigned)p[10] << 8) | p[11]);
    if (questions > 16 || records > 64) return;
    for (i = 0; i < questions; ++i) { if (read_name(p, size, &pos, name, sizeof(name)) || pos + 4 > size) return; pos += 4; }
    for (i = 0; i < records; ++i) {
        unsigned type, length; char expected[64];
        if (read_name(p, size, &pos, name, sizeof(name)) || pos + 10 > size) return;
        type = ((unsigned)p[pos] << 8) | p[pos + 1];
        length = ((unsigned)p[pos + 8] << 8) | p[pos + 9];
        pos += 10;
        if (pos + length > size) return;
        snprintf(expected, sizeof(expected), "iTunes_Ctrl_%s._dacp._tcp.local", id);
        if (type == 33 && length >= 6 && !strcasecmp(name, expected))
            airtizen_dacp_found(id, (unsigned short)(((unsigned)p[pos + 4] << 8) | p[pos + 5]));
        pos += length;
    }
}
/* Two questions: SRV of the sender's instance, and PTR of the service type
 * (some responders answer the browse with the SRV as an additional record). */
static int query_port(const char *id) {
    unsigned char packet[160]; size_t n = 12, service; char label[32];
    snprintf(label, sizeof(label), "iTunes_Ctrl_%s", id);
    memset(packet, 0, sizeof(packet)); packet[5] = 2;
    packet[n++] = (unsigned char)strlen(label); memcpy(packet + n, label, strlen(label)); n += strlen(label);
    service = n;
    memcpy(packet + n, "\005_dacp\004_tcp\005local", 18); n += 18;
    packet[n++] = 0; packet[n++] = 33; packet[n++] = 0; packet[n++] = 1;               /* SRV IN */
    packet[n++] = 0xc0 | (unsigned char)(service >> 8); packet[n++] = (unsigned char)service; /* _dacp._tcp.local */
    packet[n++] = 0; packet[n++] = 12; packet[n++] = 0; packet[n++] = 1;               /* PTR IN */
    return airtizen_mdns_send_query(packet, n);
}

/* ---- worker: one HTTP request per command, latest command wins ---- */
static char g_stage[96];
static int send_command(struct in_addr address, unsigned short port, const char *remote, const char *command) {
    int fd, ok = 0; struct sockaddr_in to; char request[256], reply[64], host[INET_ADDRSTRLEN]; ssize_t n;
    struct timeval timeout = {2, 0};
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { snprintf(g_stage, sizeof(g_stage), "socket errno=%d", errno); return 0; }
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(port); to.sin_addr = address;
    inet_ntop(AF_INET, &address, host, sizeof(host));
    if (!connect(fd, (struct sockaddr *)&to, sizeof(to))) {
        int length = snprintf(request, sizeof(request), "GET /ctrl-int/1/%s HTTP/1.1\r\nHost: %s:%u\r\nActive-Remote: %s\r\nConnection: close\r\n\r\n", command, host, (unsigned)port, remote);
        if (send(fd, request, (size_t)length, 0) != length) snprintf(g_stage, sizeof(g_stage), "send to port %u errno=%d", (unsigned)port, errno);
        else if ((n = recv(fd, reply, sizeof(reply) - 1, 0)) <= 12) snprintf(g_stage, sizeof(g_stage), "no reply from port %u errno=%d", (unsigned)port, errno);
        else {
            char *end;
            reply[n] = 0; end = strpbrk(reply, "\r\n"); if (end) *end = 0;
            ok = !strncmp(reply + 9, "20", 2);
            snprintf(g_stage, sizeof(g_stage), "port %u replied \"%.40s\"", (unsigned)port, reply);
        }
    } else snprintf(g_stage, sizeof(g_stage), "connect to port %u errno=%d", (unsigned)port, errno);
    close(fd);
    return ok;
}
static void *worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        char command[16], remote[16], id[17], note[200]; struct in_addr address; unsigned short port; unsigned session; int ok, tries;
        while (!g_command[0]) pthread_cond_wait(&g_wake, &g_lock);
        snprintf(command, sizeof(command), "%s", g_command); g_command[0] = 0; ok = 0; g_stage[0] = 0;
        if (!g_valid) continue;
        session = g_session; snprintf(id, sizeof(id), "%s", g_id); snprintf(remote, sizeof(remote), "%s", g_remote);
        for (tries = 0; tries < 2 && g_valid && session == g_session; ++tries) {
            if (!g_port) {
                int attempt;
                for (attempt = 0; attempt < 3 && !g_port && g_valid && session == g_session; ++attempt) {
                    struct timespec until; struct timeval now; int sent;
                    pthread_mutex_unlock(&g_lock); sent = query_port(id); pthread_mutex_lock(&g_lock);
                    if (sent) snprintf(g_stage, sizeof(g_stage), "mDNS query not sent (discovery stopped)");
                    gettimeofday(&now, NULL); until.tv_sec = now.tv_sec + 1; until.tv_nsec = now.tv_usec * 1000;
                    while (!g_port && g_valid && session == g_session && pthread_cond_timedwait(&g_wake, &g_lock, &until) != ETIMEDOUT) {}
                }
                if (!g_port) { if (!strstr(g_stage, "not sent")) snprintf(g_stage, sizeof(g_stage), "sender does not offer DACP remote control"); break; }
                snprintf(note, sizeof(note), "Remote control ready (sender DACP port %u)", (unsigned)g_port);
                pthread_mutex_unlock(&g_lock); airtizen_core_note(note); pthread_mutex_lock(&g_lock);
            }
            if (!strcmp(command, "resolve")) { ok = 1; break; } /* lookup only */
            port = g_port; address = g_address;
            pthread_mutex_unlock(&g_lock);
            ok = send_command(address, port, remote, command);
            pthread_mutex_lock(&g_lock);
            if (ok) { ++g_sent; break; }
            if (session == g_session) g_port = 0; /* stale port: resolve again once */
        }
        if (strcmp(command, "resolve") || !ok) {
            if (!strcmp(command, "resolve")) snprintf(note, sizeof(note), "Remote control hidden: %s", g_stage);
            else snprintf(note, sizeof(note), "Remote control %s %s: %s", command, ok ? "sent" : "failed", g_stage);
            pthread_mutex_unlock(&g_lock); airtizen_core_note(note); pthread_mutex_lock(&g_lock);
        }
    }
    return NULL;
}
static void queue_locked(const char *command) {
    if (!g_worker_started && !pthread_create(&g_worker, NULL, worker, NULL)) { pthread_detach(g_worker); g_worker_started = 1; }
    if (g_worker_started) { snprintf(g_command, sizeof(g_command), "%s", command); pthread_cond_broadcast(&g_wake); }
}
int airtizen_dacp_command(const char *command) {
    static const char *allowed[] = {"playpause", "nextitem", "previtem", "pause", "play", NULL};
    unsigned i; int result = -1;
    for (i = 0; command && allowed[i]; ++i) if (!strcmp(command, allowed[i])) break;
    if (!command || !allowed[i]) return -1;
    pthread_mutex_lock(&g_lock);
    if (g_valid) {
        queue_locked(command);
        result = g_worker_started ? 0 : -1;
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}
