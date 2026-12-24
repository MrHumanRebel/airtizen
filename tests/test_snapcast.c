/* The Snapcast client against a simulated snapserver on the loopback
 * interface: hello, time sync with a server clock 5 s ahead, PCM and FLAC
 * streams played at the right moment, volume, and an unsupported codec. */
#define SNAPCAST_GROUP "127.0.0.1"
#define SNAPCAST_MDNS_PORT 15354
#include "../native/src/airtizen_snapcast.c"
#include <assert.h>

static pthread_mutex_t fed_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t first_sound, sound_value_at; static long silent_frames, sound_frames; static int fed_rate, fed_channels, ended, sound_value;
static float fed_gain; static char fed_codec[16]; static int64_t sent_first;
void airtizen_core_note(const char *message) { (void)message; }
void airtizen_mdns_identity(char *name, size_t name_size, char *id, size_t id_size) { snprintf(name, name_size, "Kitchen \"TV\""); snprintf(id, id_size, "112233445566"); }
int airtizen_core_feed(const int16_t *pcm, size_t frames, int channels, int rate, float gain, const char *name, const char *codec) {
    int64_t now = now_us(); (void)name;
    pthread_mutex_lock(&fed_lock);
    fed_rate = rate; fed_channels = channels; fed_gain = gain; snprintf(fed_codec, sizeof(fed_codec), "%s", codec);
    if (pcm[0] == 0 && pcm[1] == 0 && !sound_frames) silent_frames += (long)frames;
    else { if (!sound_frames) first_sound = now; sound_frames += (long)frames; sound_value = pcm[0]; sound_value_at = now; }
    pthread_mutex_unlock(&fed_lock);
    return 0;
}
void airtizen_core_feed_end(void) { pthread_mutex_lock(&fed_lock); ++ended; pthread_mutex_unlock(&fed_lock); }

#define AHEAD 5000000 /* the server clock runs 5 s ahead of ours */
static int listener(int port) {
    struct sockaddr_in a; int yes = 1, fd = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(!bind(fd, (struct sockaddr *)&a, sizeof(a)) && !listen(fd, 2));
    return fd;
}
static void server_send(int fd, unsigned type, const void *payload, size_t size, int64_t received) {
    unsigned char head[26]; int64_t now = now_us() + AHEAD;
    memset(head, 0, sizeof(head)); put16(head, type);
    put32(head + 6, (uint32_t)(now / 1000000)); put32(head + 10, (uint32_t)(now % 1000000));
    put32(head + 14, (uint32_t)(received / 1000000)); put32(head + 18, (uint32_t)(received % 1000000));
    put32(head + 22, (uint32_t)size);
    assert(send(fd, head, 26, 0) == 26);
    if (size) assert(send(fd, payload, size, 0) == (ssize_t)size);
}
static void read_exact(int fd, unsigned char *p, size_t n) { while (n) { ssize_t k = recv(fd, p, n, 0); assert(k > 0); p += k; n -= (size_t)k; } }
static void json_message(int fd, unsigned type, const char *json) {
    unsigned char p[512]; size_t n = strlen(json); put32(p, (uint32_t)n); memcpy(p + 4, json, n); server_send(fd, type, p, n + 4, 0);
}
static void codec_message(int fd, const char *codec, const unsigned char *data, size_t size) {
    unsigned char p[256]; size_t n = strlen(codec);
    put32(p, (uint32_t)n); memcpy(p + 4, codec, n); put32(p + 4 + n, (uint32_t)size); memcpy(p + 8 + n, data, size);
    server_send(fd, CODEC_HEADER, p, 8 + n + size, 0);
}
/* Accepts the client, checks its hello, then answers time requests and sends
 * a chunk every period_us for the given time. */
typedef void (*chunk_maker)(int index, unsigned char *out, size_t *size);
static int64_t serve(int fd, chunk_maker make, int period_us, int chunks) {
    unsigned char head[26], body[1024]; int64_t next = now_us() + 300000, first = 0; int sent = 0;
    while (sent < chunks) {
        fd_set r; struct timeval wait = { 0, 2000 };
        FD_ZERO(&r); FD_SET(fd, &r);
        if (select(fd + 1, &r, NULL, NULL, &wait) == 1) {
            uint32_t size; read_exact(fd, head, 26); size = u32(head + 22); assert(size <= sizeof(body)); read_exact(fd, body, size);
            if ((head[0] | head[1] << 8) == TIME) {
                int64_t received = now_us() + AHEAD; unsigned char latency[8]; int64_t c2s = received - tv(head + 6);
                put32(latency, (uint32_t)(c2s / 1000000)); put32(latency + 4, (uint32_t)(c2s % 1000000));
                server_send(fd, TIME, latency, 8, received);
            }
        }
        if (now_us() >= next) {
            unsigned char chunk_buf[16384]; size_t size; int64_t ts = now_us() + AHEAD;
            make(sent, chunk_buf + 12, &size);
            put32(chunk_buf, (uint32_t)(ts / 1000000)); put32(chunk_buf + 4, (uint32_t)(ts % 1000000)); put32(chunk_buf + 8, (uint32_t)size);
            server_send(fd, WIRE_CHUNK, chunk_buf, size + 12, 0);
            if (!sent) first = now_us();
            ++sent; next += period_us;
        }
    }
    return first;
}
static void pcm_chunk(int index, unsigned char *out, size_t *size) {
    int i; int16_t v = (int16_t)(1000 + index);
    for (i = 0; i < 960; ++i) { memcpy(out + i * 4, &v, 2); v = (int16_t)-v; memcpy(out + i * 4 + 2, &v, 2); v = (int16_t)-v; }
    *size = 960 * 4;
}
static unsigned crc8(const unsigned char *p, size_t n) { unsigned c = 0; size_t i; int b; for (i = 0; i < n; ++i) { c ^= p[i]; for (b = 0; b < 8; ++b) c = (c & 0x80) ? ((c << 1) ^ 0x07) & 0xff : (c << 1) & 0xff; } return c; }
static unsigned crc16(const unsigned char *p, size_t n) { unsigned c = 0; size_t i; int b; for (i = 0; i < n; ++i) { c ^= (unsigned)p[i] << 8; for (b = 0; b < 8; ++b) c = (c & 0x8000) ? ((c << 1) ^ 0x8005) & 0xffff : (c << 1) & 0xffff; } return c; }
/* One FLAC frame: 1152 samples at 44.1 kHz, 16-bit stereo, both channels constant. */
static void flac_chunk(int index, unsigned char *out, size_t *size) {
    unsigned char *p = out; unsigned c; int ch; int16_t v = 1234;
    *p++ = 0xFF; *p++ = 0xF8; *p++ = 0x39; *p++ = 0x18; *p++ = (unsigned char)(index & 0x7f);
    *p = (unsigned char)crc8(out, 5); ++p;
    for (ch = 0; ch < 2; ++ch) { *p++ = 0x00; *p++ = (unsigned char)(v >> 8); *p++ = (unsigned char)v; }
    c = crc16(out, (size_t)(p - out)); *p++ = (unsigned char)(c >> 8); *p++ = (unsigned char)c;
    *size = (size_t)(p - out);
}
static void status(char *out) { airtizen_snapcast_json(out, 512); }
static int wait_state(const char *want) { char s[512]; int k; for (k = 0; k < 100; ++k) { status(s); if (strstr(s, want)) return 1; usleep(30000); } puts(s); return 0; }

int main(void) {
    int pcm_server = listener(11704), flac_server = listener(11705), fd; unsigned char head[26], hello[1024]; uint32_t size; char s[512];
    int64_t first;
    assert(airtizen_snapcast_set("2") == -1 && airtizen_snapcast_set("1,host.example") == -1 && airtizen_snapcast_set("1,10.0.0.1:99999") == -1);
    status(s); assert(strstr(s, "\"state\":\"off\""));

    /* PCM: played (buffer - latency) after its timestamp, on our clock. */
    assert(!airtizen_snapcast_set("1,127.0.0.1:11704"));
    fd = accept(pcm_server, NULL, NULL); assert(fd >= 0);
    read_exact(fd, head, 26); assert((head[0] | head[1] << 8) == HELLO); size = u32(head + 22); assert(size < sizeof(hello)); read_exact(fd, hello, size); hello[size] = 0;
    assert(strstr((char *)hello + 4, "\"HostName\":\"Kitchen \\\"TV\\\"\"") && strstr((char *)hello + 4, "\"ID\":\"11:22:33:44:55:66\""));
    json_message(fd, SERVER_SETTINGS, "{\"bufferMs\":400,\"latency\":100,\"muted\":false,\"volume\":50}");
    { unsigned char wav[44] = { 'R','I','F','F',36,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0, 1,0, 2,0, 0x80,0xBB,0,0, 0,0xEE,2,0, 4,0, 16,0, 'd','a','t','a',0,0,0,0 };
      codec_message(fd, "pcm", wav, sizeof(wav)); }
    first = serve(fd, pcm_chunk, 20000, 40);
    usleep(500000);
    pthread_mutex_lock(&fed_lock);
    /* Fed LEAD_US early, 300 ms after the timestamp; the server clock offset is removed. */
    assert(sound_frames == 40 * 960);
    assert(first_sound - first > 300000 - LEAD_US - 25000 && first_sound - first < 300000 - LEAD_US + 25000);
    assert(silent_frames > 48L * (LEAD_US - 30000) / 1000 && silent_frames < 48L * (LEAD_US + 30000) / 1000); /* the lead, as silence */
    assert(fed_rate == 48000 && fed_channels == 2 && !strcmp(fed_codec, "Snapcast PCM") && sound_value == 1039);
    assert(fabsf(fed_gain - 0.2403f) < 0.001f); /* volume 50 */
    pthread_mutex_unlock(&fed_lock);
    status(s); assert(strstr(s, "\"state\":\"playing\"") && strstr(s, "\"server\":\"127.0.0.1:11704\"") && strstr(s, "\"codec\":\"pcm\"") && strstr(s, "\"volume\":50"));

    /* FLAC from another server: the change reconnects at once. */
    pthread_mutex_lock(&fed_lock); sound_frames = 0; silent_frames = 0; pthread_mutex_unlock(&fed_lock);
    assert(!airtizen_snapcast_set("1,127.0.0.1:11705"));
    close(fd);
    fd = accept(flac_server, NULL, NULL); assert(fd >= 0);
    read_exact(fd, head, 26); size = u32(head + 22); read_exact(fd, hello, size);
    json_message(fd, SERVER_SETTINGS, "{\"bufferMs\":300,\"latency\":0,\"muted\":false,\"volume\":100}");
    { unsigned char info[42] = { 'f','L','a','C', 0x80, 0, 0, 34, 0x04,0x80, 0x04,0x80, 0,0,0, 0,0,0 };
      uint64_t v = (uint64_t)44100 << 44 | (uint64_t)1 << 41 | (uint64_t)15 << 36; int k;
      for (k = 0; k < 8; ++k) info[18 + k] = (unsigned char)(v >> (56 - 8 * k));
      codec_message(fd, "flac", info, sizeof(info)); }
    serve(fd, flac_chunk, 26122, 20);
    usleep(500000);
    pthread_mutex_lock(&fed_lock);
    assert(sound_frames == 20 * 1152 && sound_value == 1234 && fed_rate == 44100 && !strcmp(fed_codec, "Snapcast FLAC") && fed_gain == 1.0f);
    pthread_mutex_unlock(&fed_lock);

    /* An unsupported codec is reported. */
    codec_message(fd, "opus", (const unsigned char *)"Opus", 4);
    assert(wait_state("codec opus not supported"));
    close(fd);

    /* Off: no reconnect, output released. */
    assert(!airtizen_snapcast_set("0"));
    assert(wait_state("\"state\":\"off\""));
    pthread_mutex_lock(&fed_lock); assert(ended >= 2); pthread_mutex_unlock(&fed_lock);
    puts("snapcast client ok");
    return 0;
}
