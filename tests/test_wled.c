/* The WLED client against a simulated light on the loopback interface. */
#define WLED_GROUP "127.0.0.1"
#define WLED_MDNS_PORT 15353
#define WLED_HTTP_PORT 18080
#include "../native/src/airtizen_wled.c"
#include <assert.h>
void airtizen_core_note(const char *message) { (void)message; }
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int power = 1, frames, bad, queries; static unsigned char first_led[3], last_led[3];
static int bound(int type, int port) { struct sockaddr_in a; int yes = 1, fd = socket(AF_INET, type, 0); setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)); memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); assert(!bind(fd, (struct sockaddr *)&a, sizeof(a))); return fd; }
static void *responder(void *unused) {
    int fd = bound(SOCK_DGRAM, WLED_MDNS_PORT); unsigned char q[512]; struct sockaddr_in from; (void)unused;
    for (;;) {
        socklen_t length = sizeof(from); ssize_t n = recvfrom(fd, q, sizeof(q), 0, (struct sockaddr *)&from, &length);
        if (n < 12) continue;
        pthread_mutex_lock(&lock); ++queries; pthread_mutex_unlock(&lock);
        q[2] = 0x84; /* the question echoed back as a response (legacy unicast) */
        sendto(fd, q, (size_t)n, 0, (struct sockaddr *)&from, length);
    }
    return NULL;
}
static void *web(void *unused) {
    int fd = bound(SOCK_STREAM, WLED_HTTP_PORT); (void)unused; listen(fd, 4);
    for (;;) {
        int c = accept(fd, NULL, NULL); char req[512], out[512]; ssize_t n = recv(c, req, sizeof(req) - 1, 0);
        if (n > 0) {
            req[n] = 0; pthread_mutex_lock(&lock);
            if (strstr(req, "GET /json/info")) snprintf(out, sizeof(out), "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"ver\":\"0.15\",\"leds\":{\"count\":600,\"rgbw\":false},\"name\":\"Desk \\\"strip\\\"\"}");
            else snprintf(out, sizeof(out), "HTTP/1.1 200 OK\r\n\r\n{\"on\":%s,\"bri\":128}", power ? "true" : "false");
            pthread_mutex_unlock(&lock);
            send(c, out, strlen(out), 0);
        }
        close(c);
    }
    return NULL;
}
static void *strip(void *unused) {
    int fd = bound(SOCK_DGRAM, REALTIME_PORT); unsigned char p[4 + CHUNK * 3]; (void)unused;
    for (;;) {
        ssize_t n = recv(fd, p, sizeof(p), 0); int start;
        if (n < 7) continue;
        start = p[2] << 8 | p[3];
        pthread_mutex_lock(&lock);
        if (p[0] != 4 || p[1] != HOLD_S || (n - 4) % 3 || (start != 0 && start != CHUNK) || (start == 0 && n != 4 + CHUNK * 3) || (start == CHUNK && n != 4 + 120 * 3)) ++bad;
        if (start == 0) { memcpy(first_led, p + 4, 3); ++frames; } else memcpy(last_led, p + n - 3, 3);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}
static void state_is(const char *want, int tenths) { char json[200] = ""; while (tenths--) { airtizen_wled_json(json, sizeof(json)); if (strstr(json, want)) return; usleep(100000); } fprintf(stderr, "wanted %s, got %s\n", want, json); assert(0); }
#define READ(name) ({ int v_; pthread_mutex_lock(&lock); v_ = name; pthread_mutex_unlock(&lock); v_; })
int main(void) {
    pthread_t t; int n; char json[200]; const char *wrong[] = {"", "3,100,0", "2,100,0", "1,4,0", "1,100,8", "2,100,0,FF0000", "2,100,0,ff0000,"};
    for (n = 0; n < (int)(sizeof(wrong) / sizeof(*wrong)); ++n) assert(airtizen_wled_set(wrong[n]) == -1);
    assert(!airtizen_wled_set("0,100,0") && !g_started); /* nothing touches the network while it is off */
    pthread_create(&t, NULL, responder, NULL); pthread_create(&t, NULL, web, NULL); pthread_create(&t, NULL, strip, NULL); usleep(100000);
    assert(!airtizen_wled_set("1,100,0"));
    state_is("\"state\":\"ready\"", 40);
    airtizen_wled_json(json, sizeof(json));
    assert(strstr(json, "\"lights\":1") && strstr(json, "\"model\":\"Desk strip\"") && strstr(json, "\"leds\":600")); /* quotes dropped */
    assert(!airtizen_wled_set("2,100,0,ff0000,0000ff"));
    state_is("\"state\":\"showing\"", 20);
    /* Colours settle (0.7 s time constant): wait for it, not a fixed time. Only the album colours (red, blue and blends): never green. */
    for (n = 0; n < 50 && !(READ(frames) > 40 && READ(first_led[1]) < 8 && READ(last_led[1]) < 8 && READ(first_led[0]) + READ(first_led[2]) > 200); ++n) usleep(100000);
    assert(READ(frames) > 40 && !READ(bad));
    pthread_mutex_lock(&lock);
    assert(first_led[1] < 8 && last_led[1] < 8 && first_led[0] + first_led[2] > 200);
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&lock); power = 0; pthread_mutex_unlock(&lock);
    state_is("\"state\":\"off\"", 60);
    n = READ(frames); usleep(500000); assert(READ(frames) == n); /* switched off: left off */
    pthread_mutex_lock(&lock); power = 1; pthread_mutex_unlock(&lock);
    state_is("\"state\":\"showing\"", 60);
    assert(!airtizen_wled_set("0,100,0")); state_is("\"state\":\"idle\"", 20);
    n = READ(frames); usleep(300000); assert(READ(frames) <= n + 1); /* stops; WLED takes its effect back by itself */
    assert(!READ(bad));
    puts("wled: discovery, realtime frames, off and stop passed");
    return 0;
}
