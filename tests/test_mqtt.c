/* The MQTT client against a simulated broker on the loopback interface:
 * CONNECT with will and login, Home Assistant discovery, retained state,
 * a command from Home Assistant, a refused login, settings validation, and
 * "offline" when switched off. */
#include "../native/src/airtizen_mqtt.c"
#include <assert.h>

static char commands[8][16]; static int command_count;
void airtizen_core_note(const char *message) { (void)message; }
void airtizen_mdns_identity(char *name, size_t name_size, char *id, size_t id_size) { snprintf(name, name_size, "Living \"Room\""); snprintf(id, id_size, "112233445566"); }
void airtizen_core_snapshot(airtizen_core_state *out) {
    memset(out, 0, sizeof(*out)); out->connected = 1;
    snprintf(out->audio, sizeof(out->audio), "playing"); snprintf(out->device, sizeof(out->device), "iPhone"); snprintf(out->codec, sizeof(out->codec), "ALAC");
}
void airtizen_metadata_snapshot(airtizen_metadata_state *out) {
    memset(out, 0, sizeof(*out)); snprintf(out->title, sizeof(out->title), "Neon Horizon"); snprintf(out->artist, sizeof(out->artist), "Aurora Lane"); snprintf(out->album, sizeof(out->album), "Afterglow");
}
int airtizen_dacp_command(const char *command) {
    if (strcmp(command, "playpause") && strcmp(command, "nextitem") && strcmp(command, "previtem")) return -1;
    if (command_count < 8) snprintf(commands[command_count++], sizeof(commands[0]), "%s", command);
    return 0;
}

static int listen_on(int *port) {
    struct sockaddr_in a; socklen_t n = sizeof(a); int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(!bind(fd, (struct sockaddr *)&a, sizeof(a)) && !listen(fd, 2));
    getsockname(fd, (struct sockaddr *)&a, &n); *port = ntohs(a.sin_port);
    return fd;
}
/* One packet: its type byte, body in out. */
static int read_packet(int fd, unsigned char *out, size_t *size) {
    unsigned char b; size_t length = 0, got = 0; unsigned shift = 0; int type;
    fd_set r; struct timeval wait = { 5, 0 };
    FD_ZERO(&r); FD_SET(fd, &r);
    if (select(fd + 1, &r, NULL, NULL, &wait) != 1 || recv(fd, &b, 1, 0) != 1) return -1;
    type = b;
    do { if (recv(fd, &b, 1, 0) != 1) return -1; length |= (size_t)(b & 127) << shift; shift += 7; } while (b & 128);
    while (got < length) { ssize_t k = recv(fd, out + got, length - got, 0); if (k <= 0) return -1; got += (size_t)k; }
    *size = length;
    return type;
}
static size_t str(const unsigned char *p, char *out, size_t max) { size_t n = (size_t)p[0] << 8 | p[1]; assert(n < max); memcpy(out, p + 2, n); out[n] = 0; return n + 2; }
static int settings(const char *text) { return airtizen_mqtt_set(text, strlen(text)); }
static const char *state(void) { static char json[512]; airtizen_mqtt_json(json, sizeof(json)); return json; }

int main(void) {
    static unsigned char body[8192]; size_t size, at; int server, port, fd, type, k, discovery = 0, online = 0, title = 0, subscribed = 0;
    char line[256], topic[160], text[128], payload[2048];
    /* Validation: six lines, IPv4, port, printable values, topic characters. */
    assert(settings("0\n\n\n\n\n") == 0 && strstr(state(), "\"state\":\"off\""));
    assert(settings("1\nkitchen.local\n1883\n\n\n") == -1);
    assert(settings("1\n10.0.0.1\n70000\n\n\n") == -1);
    assert(settings("1\n10.0.0.1\n1883\nuser\npass\nbad topic") == -1);
    assert(settings("1\n10.0.0.1\n1883\nuser\npass\n/lead") == -1);
    assert(settings("1\n10.0.0.1\n1883\nu\001\npass\n") == -1);
    assert(settings("1\n10.0.0.1\n1883\n") == -1);
    assert(settings("0\n\n\n\n\n") == 0);

    server = listen_on(&port);
    snprintf(line, sizeof(line), "1\n127.0.0.1\n%d\nha\nsecret\nhome/tv", port);
    assert(settings(line) == 0);
    assert(!strstr(state(), "secret"));
    fd = accept(server, NULL, NULL); assert(fd >= 0);
    /* CONNECT: protocol 4, clean session, will retained, login. */
    assert(read_packet(fd, body, &size) == 0x10);
    at = str(body, text, sizeof(text)); assert(!strcmp(text, "MQTT") && body[at] == 4);
    assert(body[at + 1] == (0x02 | 0x04 | 0x20 | 0x40 | 0x80) && body[at + 3] == 60);
    at += 4; at += str(body + at, text, sizeof(text)); assert(!strcmp(text, "airtizen-112233445566"));
    at += str(body + at, text, sizeof(text)); assert(!strcmp(text, "home/tv/availability"));
    at += str(body + at, text, sizeof(text)); assert(!strcmp(text, "offline"));
    at += str(body + at, text, sizeof(text)); assert(!strcmp(text, "ha"));
    at += str(body + at, text, sizeof(text)); assert(!strcmp(text, "secret") && at == size);
    { unsigned char ack[4] = { 0x20, 2, 0, 0 }; assert(send(fd, ack, 4, 0) == 4); }
    /* Then: online, discovery (6 sensors, 3 buttons), SUBSCRIBE, retained state. */
    for (k = 0; k < 40 && !(subscribed && title); ++k) {
        type = read_packet(fd, body, &size); assert(type >= 0);
        if (type == 0x82) { subscribed = 1; continue; }
        if ((type & 0xF0) != 0x30) continue;
        assert(type == 0x31); /* everything retained */
        at = str(body, topic, sizeof(topic)); memcpy(payload, body + at, size - at); payload[size - at] = 0;
        if (!strcmp(topic, "home/tv/availability")) { assert(!strcmp(payload, "online")); online = 1; }
        if (!strncmp(topic, "homeassistant/", 14)) {
            ++discovery;
            assert(strstr(payload, "\"name\":\"Living \\\"Room\\\"\"") && strstr(payload, "\"availability_topic\":\"home/tv/availability\""));
            if (!strcmp(topic, "homeassistant/button/airtizen_112233445566/playpause/config")) assert(strstr(payload, "\"command_topic\":\"home/tv/command\""));
        }
        if (!strcmp(topic, "home/tv/title")) { assert(!strcmp(payload, "Neon Horizon")); title = 1; }
        if (!strcmp(topic, "home/tv/status")) assert(!strcmp(payload, "playing"));
    }
    assert(online && discovery == 9 && subscribed && title);
    assert(strstr(state(), "\"state\":\"connected\"") && strstr(state(), "\"broker\":\"127.0.0.1:"));
    /* Home Assistant presses Next. */
    {
        unsigned char p[64]; const char *t = "home/tv/command"; size_t n = strlen(t);
        p[0] = 0x30; p[1] = (unsigned char)(2 + n + 4); p[2] = 0; p[3] = (unsigned char)n; memcpy(p + 4, t, n); memcpy(p + 4 + n, "next", 4);
        assert(send(fd, p, 4 + n + 4, 0) == (ssize_t)(4 + n + 4));
    }
    for (k = 0; k < 50 && !command_count; ++k) usleep(20000);
    assert(command_count == 1 && !strcmp(commands[0], "nextitem") && strstr(state(), "\"command\":\"nextitem\""));
    /* Off: "offline" retained, then DISCONNECT. */
    assert(settings("0\n127.0.0.1\n1883\nha\nsecret\nhome/tv") == 0);
    for (k = 0, online = 1; k < 20; ++k) {
        type = read_packet(fd, body, &size); assert(type >= 0);
        if (type == 0x31) { at = str(body, topic, sizeof(topic)); if (!strcmp(topic, "home/tv/availability")) { assert(!memcmp(body + at, "offline", 7)); online = 0; } }
        if (type == 0xE0) break;
    }
    assert(!online && type == 0xE0);
    close(fd);
    /* A wrong password: the broker's refusal is named. */
    snprintf(line, sizeof(line), "1\n127.0.0.1\n%d\nha\nwrong\n", port);
    assert(settings(line) == 0);
    fd = accept(server, NULL, NULL); assert(fd >= 0);
    assert(read_packet(fd, body, &size) == 0x10);
    { unsigned char ack[4] = { 0x20, 2, 0, 4 }; assert(send(fd, ack, 4, 0) == 4); }
    for (k = 0; k < 100 && !strstr(state(), "wrong user name or password"); ++k) usleep(20000);
    assert(strstr(state(), "\"state\":\"error\"") && strstr(state(), "wrong user name or password"));
    assert(settings("0\n\n\n\n\n") == 0);
    close(fd); close(server);
    puts("mqtt: connect, will, discovery, retained state, command, refusal and validation passed");
    return 0;
}
