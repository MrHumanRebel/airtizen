/* The DLNA renderer driven as a control point would: SSDP search, description,
 * SOAP control, eventing, all on the loopback interface. */
#define DLNA_SSDP_PORT 11900
#define DLNA_HTTP_PORT 18200
#include "../native/src/airtizen_dlna.c"
#include "../native/src/airtizen_playback.c"
#include <assert.h>
void airtizen_core_note(const char *message) { (void)message; }
static int photo_resets;
void airtizen_photo_reset(void) { ++photo_resets; }
void airtizen_mdns_identity(char *name, size_t name_size, char *id, size_t id_size) { snprintf(name, name_size, "Living & Room"); snprintf(id, id_size, "112233445566"); }

static pthread_mutex_t events_lock = PTHREAD_MUTEX_INITIALIZER;
static char events[65536];
static void *listener(void *arg) {
    int fd = *(int *)arg;
    for (;;) {
        int c = accept(fd, NULL, NULL); char buf[16384]; ssize_t n, have = 0;
        if (c < 0) return NULL;
        while ((n = recv(c, buf + have, sizeof(buf) - 1 - (size_t)have, 0)) > 0) { have += n; buf[have] = 0; if (strstr(buf, "</e:propertyset>")) break; }
        send(c, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", 38, 0); close(c);
        pthread_mutex_lock(&events_lock); if (have > 0 && strlen(events) + (size_t)have < sizeof(events)) strcat(events, buf); pthread_mutex_unlock(&events_lock);
    }
}
static int saw(const char *text) {
    int k, found = 0;
    for (k = 0; k < 40 && !found; ++k) { pthread_mutex_lock(&events_lock); found = strstr(events, text) != NULL; pthread_mutex_unlock(&events_lock); if (!found) usleep(50000); }
    return found;
}
static const char *http(const char *request) {
    static char out[32768]; struct sockaddr_in a; ssize_t n, have = 0; int fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(DLNA_HTTP_PORT); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(!connect(fd, (struct sockaddr *)&a, sizeof(a)));
    send(fd, request, strlen(request), 0);
    while ((n = recv(fd, out + have, sizeof(out) - 1 - (size_t)have, 0)) > 0) have += n;
    out[have] = 0; close(fd); return out;
}
static const char *action(const char *service, const char *name, const char *args) {
    static char req[8192]; char body[6144];
    snprintf(body, sizeof(body), "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
        "<u:%s xmlns:u=\"urn:schemas-upnp-org:service:%s:1\"><InstanceID>0</InstanceID>%s</u:%s></s:Body></s:Envelope>", name, service, args, name);
    snprintf(req, sizeof(req), "POST /dlna/%s/control HTTP/1.1\r\nHost: x\r\nContent-Type: text/xml\r\nSOAPACTION: \"urn:schemas-upnp-org:service:%s:1#%s\"\r\n"
        "Content-Length: %lu\r\n\r\n%s", service, service, name, (unsigned long)strlen(body), body);
    return http(req);
}
static const char *transport_state(void) {
    static char s[32]; const char *r = action("AVTransport", "GetTransportInfo", ""), *p = strstr(r, "<CurrentTransportState>");
    assert(p); sscanf(p + 23, "%31[^<]", s); return s;
}
int main(void) {
    struct sockaddr_in a, from; struct in_addr lo; socklen_t len; char reply_buf[2048], sid[64]; ssize_t n; const char *r;
    int udp = socket(AF_INET, SOCK_DGRAM, 0), cb = socket(AF_INET, SOCK_STREAM, 0), yes = 1; pthread_t t; airtizen_playback_state p;
    struct timeval tv = { 2, 0 };
    lo.s_addr = htonl(INADDR_LOOPBACK);
    assert(!airtizen_dlna_start(lo));
    assert(airtizen_dlna_port() == DLNA_HTTP_PORT);

    /* SSDP search answered with the description location. */
    setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(DLNA_SSDP_PORT); a.sin_addr = lo;
    { const char *q = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n\r\n";
      sendto(udp, q, strlen(q), 0, (struct sockaddr *)&a, sizeof(a)); }
    len = sizeof(from); n = recvfrom(udp, reply_buf, sizeof(reply_buf) - 1, 0, (struct sockaddr *)&from, &len);
    assert(n > 0); reply_buf[n] = 0;
    assert(strstr(reply_buf, "LOCATION: http://127.0.0.1:18200/dlna/device.xml\r\n"));
    assert(strstr(reply_buf, "USN: uuid:61697274-697a-656e-8000-112233445566::urn:schemas-upnp-org:device:MediaRenderer:1\r\n"));

    /* Descriptions. */
    r = http("GET /dlna/device.xml HTTP/1.1\r\nHost: x\r\n\r\n");
    assert(strstr(r, "200 OK") && strstr(r, "<friendlyName>Living &amp; Room</friendlyName>") && strstr(r, "<controlURL>/dlna/AVTransport/control</controlURL>"));
    r = http("GET /dlna/AVTransport.xml HTTP/1.1\r\n\r\n");
    assert(strstr(r, "<name>SetAVTransportURI</name>") && strstr(r, "<allowedValue>PAUSED_PLAYBACK</allowedValue>") && strstr(r, "<stateVariable sendEvents=\"yes\"><name>LastChange</name>"));
    assert(strstr(r, "</scpd>"));
    r = http("GET /dlna/RenderingControl.xml HTTP/1.1\r\n\r\n"); assert(strstr(r, "<maximum>100</maximum>") && strstr(r, "</scpd>"));
    r = http("GET /dlna/ConnectionManager.xml HTTP/1.1\r\n\r\n"); assert(strstr(r, "<name>GetProtocolInfo</name>") && strstr(r, "</scpd>"));
    assert(strstr(http("GET /dlna/nothing HTTP/1.1\r\n\r\n"), "404"));

    /* Eventing: the initial event arrives after the subscription. */
    setsockopt(cb, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(18300); a.sin_addr = lo;
    assert(!bind(cb, (struct sockaddr *)&a, sizeof(a)) && !listen(cb, 4));
    pthread_create(&t, NULL, listener, &cb);
    r = http("SUBSCRIBE /dlna/AVTransport/event HTTP/1.1\r\nHOST: x\r\nCALLBACK: <http://127.0.0.1:18300/cb/avt>\r\nNT: upnp:event\r\nTIMEOUT: Second-300\r\n\r\n");
    assert(strstr(r, "200 OK") && strstr(r, "TIMEOUT: Second-300"));
    assert(sscanf(strstr(r, "SID: ") + 5, "%63[^\r]", sid) == 1);
    assert(saw("NOTIFY /cb/avt HTTP/1.1") && saw("TransportState val=&quot;NO_MEDIA_PRESENT&quot;"));
    assert(strstr(http("SUBSCRIBE /dlna/AVTransport/event HTTP/1.1\r\nSID: uuid:none\r\n\r\n"), "412"));

    /* SetAVTransportURI keeps the URL; Play starts the shared-media player. */
    assert(strstr(action("AVTransport", "SetAVTransportURI", "<CurrentURI>http://192.0.2.1/a.mp4?x=1&amp;y=2</CurrentURI><CurrentURIMetaData>&lt;DIDL-Lite/&gt;</CurrentURIMetaData>"), "SetAVTransportURIResponse"));
    airtizen_playback_snapshot(&p); assert(!p.active);
    assert(!strcmp(transport_state(), "STOPPED"));
    assert(strstr(action("AVTransport", "Play", "<Speed>1</Speed>"), "PlayResponse"));
    airtizen_playback_snapshot(&p); assert(p.active && !strcmp(p.url, "http://192.0.2.1/a.mp4?x=1&y=2") && photo_resets == 1);
    assert(!strcmp(transport_state(), "TRANSITIONING"));
    airtizen_playback_report(p.generation, 12.5, 100, 1, 0, 0);
    assert(!strcmp(transport_state(), "PLAYING"));
    assert(saw("TransportState val=&quot;PLAYING&quot;"));
    r = action("AVTransport", "GetPositionInfo", "");
    assert(strstr(r, "<RelTime>0:00:12</RelTime>") && strstr(r, "<TrackDuration>0:01:40</TrackDuration>") && strstr(r, "<TrackMetaData>&lt;DIDL-Lite/&gt;</TrackMetaData>"));
    assert(strstr(r, "<TrackURI>http://192.0.2.1/a.mp4?x=1&amp;y=2</TrackURI>"));
    assert(strstr(action("AVTransport", "Pause", ""), "PauseResponse") && !strcmp(transport_state(), "PAUSED_PLAYBACK"));
    assert(strstr(action("AVTransport", "GetCurrentTransportActions", ""), "<Actions>Play,Stop,Seek</Actions>"));
    assert(strstr(action("AVTransport", "Seek", "<Unit>REL_TIME</Unit><Target>0:00:30.000</Target>"), "SeekResponse"));
    airtizen_playback_snapshot(&p); assert(p.seek == 30 && p.rate == 0);
    assert(strstr(action("AVTransport", "Seek", "<Unit>REL_TIME</Unit><Target>soon</Target>"), "<errorCode>711</errorCode>"));
    assert(strstr(action("AVTransport", "Play", ""), "PlayResponse")); airtizen_playback_snapshot(&p); assert(p.rate == 1);
    assert(strstr(action("AVTransport", "Record", ""), "<errorCode>401</errorCode>"));
    assert(strstr(action("AVTransport", "SetAVTransportURI", "<CurrentURI>file:///etc/passwd</CurrentURI>"), "<errorCode>714</errorCode>"));

    /* Volume is kept and reported. */
    assert(strstr(action("RenderingControl", "SetVolume", "<Channel>Master</Channel><DesiredVolume>35</DesiredVolume>"), "SetVolumeResponse"));
    assert(strstr(action("RenderingControl", "GetVolume", "<Channel>Master</Channel>"), "<CurrentVolume>35</CurrentVolume>"));
    assert(strstr(action("RenderingControl", "SetVolume", "<Channel>Master</Channel><DesiredVolume>101</DesiredVolume>"), "<errorCode>402</errorCode>"));
    assert(strstr(action("ConnectionManager", "GetProtocolInfo", ""), "http-get:*:video/mp4:*"));

    /* AirPlay takes the player over: the DLNA transport stops. */
    airtizen_playback_play("http://192.0.2.9/airplay.m3u8", 0);
    assert(!strcmp(transport_state(), "STOPPED"));
    assert(strstr(action("AVTransport", "Pause", ""), "<errorCode>701</errorCode>"));
    airtizen_playback_snapshot(&p); assert(p.active && strstr(p.url, "airplay")); /* untouched */
    assert(strstr(action("AVTransport", "Stop", ""), "StopResponse"));
    airtizen_playback_snapshot(&p); assert(p.active); /* Stop leaves AirPlay alone */

    { char req[256]; snprintf(req, sizeof(req), "UNSUBSCRIBE /dlna/AVTransport/event HTTP/1.1\r\nSID: %s\r\n\r\n", sid); assert(strstr(http(req), "200 OK")); }
    airtizen_dlna_stop();
    assert(airtizen_dlna_port() == 0);
    assert(!airtizen_dlna_start(lo)); airtizen_dlna_stop();
    puts("dlna renderer ok");
    return 0;
}
