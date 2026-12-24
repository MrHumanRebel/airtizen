/* The Govee client against a simulated light on the loopback interface. */
#define GOVEE_GROUP "127.0.0.1"
#include "../native/src/airtizen_govee.c"
#include <assert.h>
void airtizen_core_note(const char *message) { (void)message; }
int airtizen_mdns_address(struct in_addr *out) { out->s_addr = htonl(INADDR_LOOPBACK); return 0; }
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int power = 1, segments, frames, bad, colorwc, turned_on, scans; static char restored[160]; static unsigned char last[ZONES * 3];
static int listen_on(int port) { struct sockaddr_in a; int fd = socket(AF_INET, SOCK_DGRAM, 0); memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); assert(!bind(fd, (struct sockaddr *)&a, sizeof(a))); return fd; }
static void answer(int fd, const char *text) { struct in_addr to; to.s_addr = htonl(INADDR_LOOPBACK); send_to(fd, to, REPLY_PORT, text); }
static int value(char c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; }
static void *lamp(void *unused) {
    int scan = listen_on(SCAN_PORT), control = listen_on(LIGHT_PORT); (void)unused;
    for (;;) {
        fd_set fds; char m[1024]; ssize_t n; FD_ZERO(&fds); FD_SET(scan, &fds); FD_SET(control, &fds); select((scan > control ? scan : control) + 1, &fds, NULL, NULL, NULL);
        if (FD_ISSET(scan, &fds) && (n = recv(scan, m, sizeof(m) - 1, 0)) > 0) { pthread_mutex_lock(&lock); ++scans; pthread_mutex_unlock(&lock); answer(scan, "{\"msg\":{\"cmd\":\"scan\",\"data\":{\"ip\":\"127.0.0.1\",\"device\":\"AA\",\"sku\":\"H619A\"}}}"); }
        if (!FD_ISSET(control, &fds) || (n = recv(control, m, sizeof(m) - 1, 0)) <= 0) continue;
        m[n] = 0; pthread_mutex_lock(&lock);
        if (strstr(m, "devStatus")) { char r[200]; snprintf(r, sizeof(r), "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":%d,\"brightness\":100,\"color\":{\"r\":10,\"g\":20,\"b\":30},\"colorTemInKelvin\":0}}}", power); answer(control, r); }
        else if (strstr(m, "\"turn\"")) ++turned_on;
        else if (strstr(m, "colorwc")) { ++colorwc; snprintf(restored, sizeof(restored), "%.150s", m); }
        else if (strstr(m, "razer")) {
            unsigned char b[128]; size_t k = 0, i; const char *p = strstr(m, "\"pt\":\"") + 6; unsigned char x = 0;
            for (; value(p[0]) >= 0; p += 4) { int c = value(p[2]), d = value(p[3]); b[k++] = (unsigned char)(value(p[0]) << 2 | value(p[1]) >> 4); if (c >= 0) b[k++] = (unsigned char)(value(p[1]) << 4 | c >> 2); if (d >= 0) b[k++] = (unsigned char)(c << 6 | d); }
            for (i = 0; i < k; ++i) x ^= b[i];
            if (x || b[0] != 0xBB || (size_t)(b[1] << 8 | b[2]) != k - 5) ++bad;
            else if (b[3] == 0xB1) segments = b[4];
            else if (b[3] == 0xB0) { ++frames; if (b[5] != ZONES || !segments || !power) ++bad; memcpy(last, b + 6, sizeof(last)); }
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}
static void state_is(const char *want, int tenths) { char json[160] = ""; while (tenths--) { airtizen_govee_json(json, sizeof(json)); if (strstr(json, want)) return; usleep(100000); } fprintf(stderr, "wanted %s, got %s\n", want, json); assert(0); }
/* Polls instead of sleeping a fixed time: done as soon as it holds. */
#define UNTIL(cond, tenths) do { int t_ = (tenths); while (!(cond) && t_--) usleep(100000); assert(cond); } while (0)
#define READ(name) ({ int v_; pthread_mutex_lock(&lock); v_ = name; pthread_mutex_unlock(&lock); v_; })
int main(void) {
    pthread_t t; int i, n; const char *wrong[] = {"", "3,100,0", "2,100,0", "1,4,0", "1,101,0", "1,100,8", "2,100,0,ff00", "2,100,0,FF0000", "2,100,0,ff0000x", "2,100,0,ff0000,", "2,100,0,111111,111111,111111,111111,111111,111111,111111"};
    for (i = 0; i < (int)(sizeof(wrong) / sizeof(*wrong)); ++i) assert(airtizen_govee_set(wrong[i]) == -1);
    assert(!g_started); assert(!airtizen_govee_set("0,100,0") && !g_started); /* nothing touches the network while it is off */
    pthread_create(&t, NULL, lamp, NULL); usleep(100000);
    assert(!airtizen_govee_set("1,100,0")); state_is("\"state\":\"ready\",\"lights\":1,\"light\":0,\"model\":\"H619A\"", 40); assert(!READ(frames) && !READ(colorwc));
    assert(!airtizen_govee_set("2,100,0,ff0000,0000ff")); state_is("showing", 30);
    n = READ(frames); usleep(2000000); n = READ(frames) - n; printf("frames in 2 s: %d\n", n); assert(n > 17 && n < 30 && !READ(bad));
    { int red = 0, blue = 0, tries = 50;
      for (;;) { red = blue = 0; pthread_mutex_lock(&lock); for (i = 0; i < ZONES; ++i) { red += last[i * 3] > 240 && last[i * 3 + 2] < 15; blue += last[i * 3 + 2] > 240 && last[i * 3] < 15; } pthread_mutex_unlock(&lock); if ((red >= 2 && blue >= 2) || !tries--) break; usleep(100000); }
      printf("zones: %d red, %d blue\n", red, blue); assert(red >= 2 && blue >= 2); }
    assert(!airtizen_govee_set("2,30,0,00ff00")); UNTIL(READ(last[1]) >= 74 && READ(last[1]) <= 78 && READ(last[0]) < 3, 60);
    pthread_mutex_lock(&lock); power = 0; pthread_mutex_unlock(&lock); state_is("\"off\"", 60); pthread_mutex_lock(&lock); bad = 0; n = frames; pthread_mutex_unlock(&lock);
    usleep(1000000); assert(READ(frames) == n && !READ(turned_on)); /* never switched on again by us */
    pthread_mutex_lock(&lock); power = 1; pthread_mutex_unlock(&lock); state_is("showing", 60);
    assert(!airtizen_govee_set("0,100,0")); state_is("idle", 20); usleep(300000);
    assert(!READ(segments) && READ(colorwc) == 1 && !READ(turned_on) && !READ(bad)); assert(strstr(restored, "\"r\":10,\"g\":20,\"b\":30"));
    n = READ(frames); usleep(500000); assert(READ(frames) == n);
    puts("Govee: search, album colours, brightness, switched-off light and restored colour passed"); return 0;
}
