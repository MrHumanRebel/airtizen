#define _GNU_SOURCE
/* DACP remote control: port discovery from an mDNS response and the exact
 * HTTP request sent to the sender. */
#include "../native/include/airtizen_dacp.h"
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static unsigned char last_query[128]; static size_t last_query_size; static int queries;
void airtizen_core_note(const char *message) { (void)message; }
int airtizen_mdns_send_query(const unsigned char *packet, size_t size) {
    assert(size <= sizeof(last_query)); memcpy(last_query, packet, size); last_query_size = size; ++queries; return 0;
}
static size_t put_name(unsigned char *p, const char **labels, unsigned count) {
    size_t n = 0; unsigned i;
    for (i = 0; i < count; ++i) { size_t l = strlen(labels[i]); p[n++] = (unsigned char)l; memcpy(p + n, labels[i], l); n += l; }
    p[n++] = 0; return n;
}
static void announce(const char *id, unsigned short port) {
    unsigned char p[256]; size_t n = 12; char label[40];
    const char *labels[4] = {label, "_dacp", "_tcp", "local"};
    snprintf(label, sizeof(label), "iTunes_Ctrl_%s", id);
    memset(p, 0, sizeof(p)); p[2] = 0x84; p[7] = 1; /* response, one answer */
    n += put_name(p + n, labels, 4);
    p[n++] = 0; p[n++] = 33; p[n++] = 0x80; p[n++] = 1; p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = 120;
    p[n++] = 0; p[n++] = 8; p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = (unsigned char)(port >> 8); p[n++] = (unsigned char)port;
    p[n++] = 0; p[n++] = 0; /* target root */
    airtizen_dacp_mdns_response(p, n);
}
static int listener(unsigned short *port) {
    struct sockaddr_in a; socklen_t l = sizeof(a); int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(!bind(fd, (struct sockaddr *)&a, sizeof(a)) && !listen(fd, 4) && !getsockname(fd, (struct sockaddr *)&a, &l));
    *port = ntohs(a.sin_port); return fd;
}
static void expect_request(int server, const char *command, const char *remote) {
    char request[512], line[64]; ssize_t n; int client = accept(server, NULL, NULL);
    assert(client >= 0);
    n = recv(client, request, sizeof(request) - 1, 0); assert(n > 0); request[n] = 0;
    snprintf(line, sizeof(line), "GET /ctrl-int/1/%s HTTP/1.1\r\n", command);
    assert(!strncmp(request, line, strlen(line)));
    snprintf(line, sizeof(line), "\r\nActive-Remote: %s\r\n", remote);
    assert(strstr(request, line));
    assert(send(client, "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n", 47, 0) == 47);
    close(client);
}
static void wait_sent(unsigned expected) { int i; for (i = 0; i < 300 && airtizen_dacp_sent() < expected; ++i) usleep(10000); assert(airtizen_dacp_sent() == expected); }

int main(void) {
    unsigned short port; int server = listener(&port);
    const unsigned char loopback[4] = {127, 0, 0, 1};
    const unsigned char mapped[16] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff,127,0,0,1};
    const unsigned char v6[16] = {0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,1};

    assert(!airtizen_dacp_available() && airtizen_dacp_command("playpause") < 0);
    airtizen_dacp_session("not-hex", "123", loopback, 4); assert(!airtizen_dacp_available());
    airtizen_dacp_session("ABCDEF0123456789", "12x", loopback, 4); assert(!airtizen_dacp_available());
    airtizen_dacp_session("ABCDEF0123456789", "1234567890", v6, 16); assert(!airtizen_dacp_available());
    /* A DACP-ID alone does not show the controls: the service must be found
     * (modern iOS sends the ID but offers no DACP service). The lookup starts
     * at once. */
    airtizen_dacp_session("ABCDEF0123456789", "1234567890", mapped, 16); assert(!airtizen_dacp_available());
    assert(airtizen_dacp_command("rm -rf") < 0 && airtizen_dacp_command("../x") < 0);

    /* Port unknown: the worker asks mDNS, the sender answers, the command goes out. */
    assert(airtizen_dacp_command("nextitem") == 0);
    { int i; for (i = 0; i < 200 && !queries; ++i) usleep(5000); }
    /* Two questions: SRV for the instance, PTR for _dacp._tcp (compressed). */
    assert(queries >= 1 && last_query[5] == 2 && last_query[last_query_size - 3] == 12);
    assert(memmem(last_query, last_query_size, "\0\0\041\0\001", 5)); /* SRV IN after the instance name */
    assert(memmem(last_query, last_query_size, "iTunes_Ctrl_ABCDEF0123456789", 28));
    announce("FFFFFFFFFFFFFFFF", 1);          /* another sender: ignored */
    announce("ABCDEF0123456789", port);
    expect_request(server, "nextitem", "1234567890");
    wait_sent(1);
    assert(airtizen_dacp_available());

    /* Port now cached: no further query. */
    assert(airtizen_dacp_command("playpause") == 0);
    expect_request(server, "playpause", "1234567890");
    { int before = queries; wait_sent(2); assert(queries == before); } /* port cached */

    /* Session ends: commands are refused. */
    airtizen_dacp_clear();
    assert(!airtizen_dacp_available() && airtizen_dacp_command("previtem") < 0);
    close(server);
    puts("dacp ok");
    return 0;
}
