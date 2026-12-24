#include "airtizen_dlna.h"
#include "airtizen_playback.h"
#include "airtizen_photo.h"
#include "airtizen_mdns.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

void airtizen_core_note(const char *message);

#ifndef DLNA_SSDP_PORT
#define DLNA_SSDP_PORT 1900
#endif
#ifndef DLNA_HTTP_PORT
#define DLNA_HTTP_PORT 49152
#endif
#define SSDP_GROUP "239.255.255.250"
#define SERVER "Linux/3.10 UPnP/1.0 AirTizen/2.5"
#define MAX_SUBS 12

enum { AVT, RCS, CMS, SERVICES };
static const char *SERVICE[SERVICES] = { "AVTransport", "RenderingControl", "ConnectionManager" };
static const char SINK[] =
    "http-get:*:video/mp4:*,http-get:*:video/x-matroska:*,http-get:*:video/webm:*,http-get:*:video/mpeg:*,"
    "http-get:*:video/mp2t:*,http-get:*:video/quicktime:*,http-get:*:video/x-msvideo:*,"
    "http-get:*:application/vnd.apple.mpegurl:*,http-get:*:audio/mpeg:*,http-get:*:audio/mp4:*,"
    "http-get:*:audio/aac:*,http-get:*:audio/flac:*,http-get:*:audio/x-flac:*,http-get:*:audio/wav:*,"
    "http-get:*:audio/x-wav:*,http-get:*:audio/ogg:*";

typedef struct { char sid[48], path[256]; struct sockaddr_in to; int service; unsigned seq; time_t expires; } subscription;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static int g_running, g_ssdp = -1, g_http = -1, g_port, g_listening, g_stop[2] = { -1, -1 };
static struct in_addr g_addr;
static char g_udn[64];
/* Below: only the DLNA thread touches these. */
static char g_uri[2049], g_meta[8192], g_state[24];
static unsigned g_generation;
static int g_volume = 100, g_mute;
static subscription g_subs[MAX_SUBS];

static void escape(const char *in, char *out, size_t n) {
    size_t o = 0;
    for (; *in && o + 7 < n; ++in) {
        const char *r = *in == '&' ? "&amp;" : *in == '<' ? "&lt;" : *in == '>' ? "&gt;" : *in == '"' ? "&quot;" : NULL;
        if (r) { memcpy(out + o, r, strlen(r)); o += strlen(r); } else out[o++] = *in;
    }
    out[o] = 0;
}
static void unescape(char *s) {
    static const char *from[] = { "&amp;", "&lt;", "&gt;", "&quot;", "&apos;" }, to[] = "&<>\"'";
    char *w = s; int k;
    while (*s) {
        for (k = 0; k < 5 && strncmp(s, from[k], strlen(from[k])); ++k) {}
        if (k < 5) { *w++ = to[k]; s += strlen(from[k]); } else *w++ = *s++;
    }
    *w = 0;
}
/* Text of <tag>...</tag> (attributes allowed), still XML-escaped. 0 if present. */
static int arg(const char *body, const char *tag, char *out, size_t n) {
    char open[64], close_tag[64]; const char *p = body, *end; size_t len;
    snprintf(open, sizeof(open), "<%s", tag); snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
    out[0] = 0;
    for (;; ++p) {
        if (!(p = strstr(p, open))) return -1;
        if (p[strlen(open)] == '>' || p[strlen(open)] == ' ' || p[strlen(open)] == '/') break;
    }
    p = strchr(p, '>');
    if (!p) return -1;
    if (p[-1] == '/') return 0;
    if (!(end = strstr(++p, close_tag))) return -1;
    len = (size_t)(end - p);
    if (len >= n) return -1;
    memcpy(out, p, len); out[len] = 0;
    return 0;
}
/* Header value (case-insensitive name), surrounding spaces and quotes removed. */
static int header(const char *head, const char *name, char *out, size_t n) {
    const char *p = head; size_t k = strlen(name), len;
    while ((p = strstr(p, "\r\n"))) {
        p += 2;
        if (!strncasecmp(p, name, k) && p[k] == ':') {
            const char *v = p + k + 1, *e = strstr(v, "\r\n");
            while (*v == ' ' || *v == '"') ++v;
            if (!e) e = v + strlen(v);
            while (e > v && (e[-1] == ' ' || e[-1] == '"')) --e;
            len = (size_t)(e - v); if (len >= n) len = n - 1;
            memcpy(out, v, len); out[len] = 0; return 0;
        }
    }
    out[0] = 0; return -1;
}
static void hms(double s, char *out, size_t n) {
    long t = s > 0 && isfinite(s) ? (long)s : 0;
    snprintf(out, n, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
}
static double parse_hms(const char *s) {
    double part[3] = { 0, 0, 0 }; int k = 0; char *end;
    for (;;) {
        double v = strtod(s, &end);
        if (end == s || k > 2) return -1;
        part[k++] = v;
        if (*end != ':') break;
        s = end + 1;
    }
    if (*end) return -1;
    return k == 3 ? part[0] * 3600 + part[1] * 60 + part[2] : k == 2 ? part[0] * 60 + part[1] : part[0];
}
static void receiver_name(char *out, size_t n) {
    char id[32]; airtizen_mdns_identity(out, n, id, sizeof(id));
    if (!out[0]) snprintf(out, n, "AirTizen");
}

/* ---------- transport state from the shared-media player ---------- */
static int ours(const airtizen_playback_state *p) { return g_generation && p->active && p->generation == g_generation; }
static const char *transport(const airtizen_playback_state *p) {
    if (!ours(p)) return g_uri[0] ? "STOPPED" : "NO_MEDIA_PRESENT";
    if (!p->ready) return "TRANSITIONING";
    return p->rate == 0 ? "PAUSED_PLAYBACK" : "PLAYING";
}
static const char *actions(const char *state) {
    return !strcmp(state, "PLAYING") ? "Pause,Stop,Seek" : !strcmp(state, "PAUSED_PLAYBACK") ? "Play,Stop,Seek" :
        !strcmp(state, "STOPPED") ? "Play" : !strcmp(state, "TRANSITIONING") ? "Stop" : "";
}
static int start_playback(void) {
    airtizen_playback_state p;
    if (airtizen_playback_play(g_uri, 0)) return -1;
    airtizen_playback_snapshot(&p); g_generation = p.generation;
    airtizen_photo_reset(); /* as AirPlay /play: the media replaces a shown photo */
    return 0;
}

/* ---------- HTTP ---------- */
static void send_all(int fd, const char *data, size_t size) {
    while (size) { ssize_t n = send(fd, data, size, 0); if (n <= 0) return; data += n; size -= (size_t)n; }
}
static void reply(int fd, const char *status, const char *extra, const char *body) {
    char head[512]; size_t len = body ? strlen(body) : 0;
    int n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\n%sContent-Length: %lu\r\nServer: " SERVER "\r\nConnection: close\r\n%s\r\n",
        status, len ? "Content-Type: text/xml; charset=\"utf-8\"\r\n" : "", (unsigned long)len, extra ? extra : "");
    send_all(fd, head, (size_t)n);
    if (len) send_all(fd, body, len);
}
static void fault(int fd, int code, const char *text) {
    char body[640];
    snprintf(body, sizeof(body), "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring>"
        "<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>%d</errorCode><errorDescription>%s</errorDescription></UPnPError>"
        "</detail></s:Fault></s:Body></s:Envelope>", code, text);
    reply(fd, "500 Internal Server Error", "EXT:\r\n", body);
}

static void device_xml(char *out, size_t n) {
    char name[96], safe[300]; size_t o; int k;
    receiver_name(name, sizeof(name)); escape(name, safe, sizeof(safe));
    o = (size_t)snprintf(out, n, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<root xmlns=\"urn:schemas-upnp-org:device-1-0\" xmlns:dlna=\"urn:schemas-dlna-org:device-1-0\">"
        "<specVersion><major>1</major><minor>0</minor></specVersion><device><deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>"
        "<friendlyName>%s</friendlyName><manufacturer>AirTizen</manufacturer><manufacturerURL>https://github.com/MrHumanRebel/airtizen</manufacturerURL>"
        "<modelDescription>AirTizen media renderer</modelDescription><modelName>AirTizen</modelName><modelNumber>2</modelNumber>"
        "<UDN>%s</UDN><dlna:X_DLNADOC>DMR-1.50</dlna:X_DLNADOC><serviceList>", safe, g_udn);
    for (k = 0; k < SERVICES && o < n; ++k)
        o += (size_t)snprintf(out + o, n - o, "<service><serviceType>urn:schemas-upnp-org:service:%s:1</serviceType><serviceId>urn:upnp-org:serviceId:%s</serviceId>"
            "<SCPDURL>/dlna/%s.xml</SCPDURL><controlURL>/dlna/%s/control</controlURL><eventSubURL>/dlna/%s/event</eventSubURL></service>",
            SERVICE[k], SERVICE[k], SERVICE[k], SERVICE[k], SERVICE[k]);
    if (o < n) snprintf(out + o, n - o, "</serviceList></device></root>\n");
}

/* Service descriptions from compact tables: "Action|iArg:Variable|oArg:Variable"
 * (i in, o out; a bare "i" is InstanceID) and "Variable:type[:a,b,c]" (! evented). */
static const char *AVT_ACTIONS[] = {
    "SetAVTransportURI|i|iCurrentURI:AVTransportURI|iCurrentURIMetaData:AVTransportURIMetaData",
    "GetMediaInfo|i|oNrTracks:NumberOfTracks|oMediaDuration:CurrentMediaDuration|oCurrentURI:AVTransportURI|oCurrentURIMetaData:AVTransportURIMetaData"
        "|oNextURI:NextAVTransportURI|oNextURIMetaData:NextAVTransportURIMetaData|oPlayMedium:PlaybackStorageMedium|oRecordMedium:RecordStorageMedium|oWriteStatus:RecordMediumWriteStatus",
    "GetTransportInfo|i|oCurrentTransportState:TransportState|oCurrentTransportStatus:TransportStatus|oCurrentSpeed:TransportPlaySpeed",
    "GetPositionInfo|i|oTrack:CurrentTrack|oTrackDuration:CurrentTrackDuration|oTrackMetaData:CurrentTrackMetaData|oTrackURI:CurrentTrackURI"
        "|oRelTime:RelativeTimePosition|oAbsTime:AbsoluteTimePosition|oRelCount:RelativeCounterPosition|oAbsCount:AbsoluteCounterPosition",
    "GetDeviceCapabilities|i|oPlayMedia:PossiblePlaybackStorageMedia|oRecMedia:PossibleRecordStorageMedia|oRecQualityModes:PossibleRecordQualityModes",
    "GetTransportSettings|i|oPlayMode:CurrentPlayMode|oRecQualityMode:CurrentRecordQualityMode",
    "GetCurrentTransportActions|i|oActions:CurrentTransportActions",
    "Play|i|iSpeed:TransportPlaySpeed", "Pause|i", "Stop|i", "Seek|i|iUnit:A_ARG_TYPE_SeekMode|iTarget:A_ARG_TYPE_SeekTarget", NULL };
static const char *AVT_VARS[] = {
    "!LastChange:string", "A_ARG_TYPE_InstanceID:ui4", "AVTransportURI:string", "AVTransportURIMetaData:string", "NextAVTransportURI:string",
    "NextAVTransportURIMetaData:string", "NumberOfTracks:ui4", "CurrentMediaDuration:string", "CurrentTrack:ui4", "CurrentTrackDuration:string",
    "CurrentTrackMetaData:string", "CurrentTrackURI:string", "RelativeTimePosition:string", "AbsoluteTimePosition:string",
    "RelativeCounterPosition:i4", "AbsoluteCounterPosition:i4", "CurrentTransportActions:string",
    "TransportState:string:STOPPED,PLAYING,PAUSED_PLAYBACK,TRANSITIONING,NO_MEDIA_PRESENT", "TransportStatus:string:OK,ERROR_OCCURRED",
    "TransportPlaySpeed:string:1", "PlaybackStorageMedium:string:NETWORK,NONE", "RecordStorageMedium:string:NOT_IMPLEMENTED",
    "RecordMediumWriteStatus:string:NOT_IMPLEMENTED", "PossiblePlaybackStorageMedia:string", "PossibleRecordStorageMedia:string",
    "PossibleRecordQualityModes:string", "CurrentPlayMode:string:NORMAL", "CurrentRecordQualityMode:string:NOT_IMPLEMENTED",
    "A_ARG_TYPE_SeekMode:string:REL_TIME,ABS_TIME", "A_ARG_TYPE_SeekTarget:string", NULL };
static const char *RCS_ACTIONS[] = {
    "GetVolume|i|iChannel:A_ARG_TYPE_Channel|oCurrentVolume:Volume", "SetVolume|i|iChannel:A_ARG_TYPE_Channel|iDesiredVolume:Volume",
    "GetMute|i|iChannel:A_ARG_TYPE_Channel|oCurrentMute:Mute", "SetMute|i|iChannel:A_ARG_TYPE_Channel|iDesiredMute:Mute", NULL };
static const char *RCS_VARS[] = { "!LastChange:string", "A_ARG_TYPE_InstanceID:ui4", "A_ARG_TYPE_Channel:string:Master", "Volume:ui2", "Mute:boolean", NULL };
static const char *CMS_ACTIONS[] = {
    "GetProtocolInfo|oSource:SourceProtocolInfo|oSink:SinkProtocolInfo", "GetCurrentConnectionIDs|oConnectionIDs:CurrentConnectionIDs",
    "GetCurrentConnectionInfo|iConnectionID:A_ARG_TYPE_ConnectionID|oRcsID:A_ARG_TYPE_RcsID|oAVTransportID:A_ARG_TYPE_AVTransportID"
        "|oProtocolInfo:A_ARG_TYPE_ProtocolInfo|oPeerConnectionManager:A_ARG_TYPE_ConnectionManager|oPeerConnectionID:A_ARG_TYPE_ConnectionID"
        "|oDirection:A_ARG_TYPE_Direction|oStatus:A_ARG_TYPE_ConnectionStatus", NULL };
static const char *CMS_VARS[] = {
    "!SourceProtocolInfo:string", "!SinkProtocolInfo:string", "!CurrentConnectionIDs:string",
    "A_ARG_TYPE_ConnectionStatus:string:OK,ContentFormatMismatch,InsufficientBandwidth,UnreliableChannel,Unknown",
    "A_ARG_TYPE_ConnectionManager:string", "A_ARG_TYPE_Direction:string:Input,Output", "A_ARG_TYPE_ProtocolInfo:string",
    "A_ARG_TYPE_ConnectionID:i4", "A_ARG_TYPE_AVTransportID:i4", "A_ARG_TYPE_RcsID:i4", NULL };

static size_t put(char *out, size_t n, size_t o, const char *fmt, const char *a, const char *b) {
    if (o < n) o += (size_t)snprintf(out + o, n - o, fmt, a, b);
    return o < n ? o : n;
}
static void scpd(int service, char *out, size_t n) {
    const char **act = service == AVT ? AVT_ACTIONS : service == RCS ? RCS_ACTIONS : CMS_ACTIONS;
    const char **var = service == AVT ? AVT_VARS : service == RCS ? RCS_VARS : CMS_VARS;
    char item[512], *field, *save, *colon, *values, *value, *save2; size_t o = 0; int k;
    o = put(out, n, o, "%s%s", "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">",
        "<specVersion><major>1</major><minor>0</minor></specVersion><actionList>");
    for (k = 0; act[k]; ++k) {
        snprintf(item, sizeof(item), "%s", act[k]);
        field = strtok_r(item, "|", &save);
        o = put(out, n, o, "<action><name>%s</name><argumentList>%s", field, "");
        while ((field = strtok_r(NULL, "|", &save))) {
            const char *dir = field[0] == 'i' ? "in" : "out";
            if (!strcmp(field, "i")) { o = put(out, n, o, "<argument><name>InstanceID</name><direction>in</direction>%s%s", "<relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>", ""); continue; }
            colon = strchr(field, ':'); *colon = 0;
            o = put(out, n, o, "<argument><name>%s</name><direction>%s</direction>", field + 1, dir);
            o = put(out, n, o, "<relatedStateVariable>%s</relatedStateVariable></argument>%s", colon + 1, "");
        }
        o = put(out, n, o, "</argumentList></action>%s%s", "", "");
    }
    o = put(out, n, o, "</actionList><serviceStateTable>%s%s", "", "");
    for (k = 0; var[k]; ++k) {
        int evented = var[k][0] == '!';
        snprintf(item, sizeof(item), "%s", var[k] + evented);
        colon = strchr(item, ':'); *colon = 0;
        values = strchr(colon + 1, ':'); if (values) *values++ = 0;
        o = put(out, n, o, "<stateVariable sendEvents=\"%s\"><name>%s</name>", evented ? "yes" : "no", item);
        o = put(out, n, o, "<dataType>%s</dataType>%s", colon + 1, "");
        if (!strcmp(item, "Volume")) o = put(out, n, o, "%s%s", "<allowedValueRange><minimum>0</minimum><maximum>100</maximum><step>1</step></allowedValueRange>", "");
        if (values) {
            o = put(out, n, o, "<allowedValueList>%s%s", "", "");
            for (value = strtok_r(values, ",", &save2); value; value = strtok_r(NULL, ",", &save2))
                o = put(out, n, o, "<allowedValue>%s</allowedValue>%s", value, "");
            o = put(out, n, o, "</allowedValueList>%s%s", "", "");
        }
        o = put(out, n, o, "</stateVariable>%s%s", "", "");
    }
    put(out, n, o, "</serviceStateTable></scpd>\n%s%s", "", "");
}

/* ---------- eventing ---------- */
static void last_change(int service, char *out, size_t n) {
    char inner[6144], uri[2400], a[16], b[16];
    if (service == AVT) {
        airtizen_playback_state p; const char *state;
        airtizen_playback_snapshot(&p); state = transport(&p);
        escape(g_uri, uri, sizeof(uri)); hms(ours(&p) ? p.duration : 0, a, sizeof(a)); memcpy(b, a, sizeof(b));
        snprintf(inner, sizeof(inner), "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"><InstanceID val=\"0\"><TransportState val=\"%s\"/>"
            "<TransportStatus val=\"OK\"/><CurrentTransportActions val=\"%s\"/><AVTransportURI val=\"%s\"/><CurrentTrackURI val=\"%s\"/>"
            "<CurrentMediaDuration val=\"%s\"/><CurrentTrackDuration val=\"%s\"/><NumberOfTracks val=\"%d\"/></InstanceID></Event>",
            state, actions(state), uri, uri, a, b, g_uri[0] ? 1 : 0);
    } else
        snprintf(inner, sizeof(inner), "<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/RCS/\"><InstanceID val=\"0\">"
            "<Volume channel=\"Master\" val=\"%d\"/><Mute channel=\"Master\" val=\"%d\"/></InstanceID></Event>", g_volume, g_mute);
    escape(inner, out, n);
}
static void notify_one(subscription *s) {
    char body[16384], changed[12288], head[640], host[32]; int fd, n, flags; fd_set w; struct timeval tv = { 1, 0 };
    if (s->service == CMS)
        snprintf(body, sizeof(body), "<?xml version=\"1.0\" encoding=\"utf-8\"?><e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
            "<e:property><SourceProtocolInfo></SourceProtocolInfo></e:property><e:property><SinkProtocolInfo>%s</SinkProtocolInfo></e:property>"
            "<e:property><CurrentConnectionIDs>0</CurrentConnectionIDs></e:property></e:propertyset>", SINK);
    else {
        last_change(s->service, changed, sizeof(changed));
        snprintf(body, sizeof(body), "<?xml version=\"1.0\" encoding=\"utf-8\"?><e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
            "<e:property><LastChange>%s</LastChange></e:property></e:propertyset>", changed);
    }
    inet_ntop(AF_INET, &s->to.sin_addr, host, sizeof(host));
    n = snprintf(head, sizeof(head), "NOTIFY %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nNT: upnp:event\r\nNTS: upnp:propchange\r\n"
        "SID: %s\r\nSEQ: %u\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n", s->path, host, ntohs(s->to.sin_port), s->sid, s->seq++, (unsigned long)strlen(body));
    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return;
    /* A control point that went away must not stall the renderer: 1 s to connect. */
    flags = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&s->to, sizeof(s->to)) && errno != EINPROGRESS) { close(fd); return; }
    FD_ZERO(&w); FD_SET(fd, &w);
    if (select(fd + 1, NULL, &w, NULL, &tv) == 1) {
        int error = 0; socklen_t len = sizeof(error);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
        if (!error) {
            char ack[256]; fd_set r;
            fcntl(fd, F_SETFL, flags);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            send_all(fd, head, (size_t)n); send_all(fd, body, strlen(body));
            FD_ZERO(&r); FD_SET(fd, &r); tv.tv_sec = 1; tv.tv_usec = 0;
            if (select(fd + 1, &r, NULL, NULL, &tv) == 1) (void)!recv(fd, ack, sizeof(ack), 0);
        }
    }
    close(fd);
}
static void notify(int service) {
    int k; time_t now = time(NULL);
    for (k = 0; k < MAX_SUBS; ++k)
        if (g_subs[k].sid[0] && g_subs[k].service == service) {
            if (g_subs[k].expires < now) g_subs[k].sid[0] = 0; else notify_one(&g_subs[k]);
        }
}
static int callback(const char *text, subscription *s) {
    char host[64]; int port = 80; const char *p = strstr(text, "http://"), *slash, *colon, *end;
    if (!p) return -1;
    p += 7; end = strchr(p, '>'); if (!end) end = p + strlen(p);
    slash = memchr(p, '/', (size_t)(end - p)); if (!slash) slash = end;
    colon = memchr(p, ':', (size_t)(slash - p));
    if ((size_t)((colon ? colon : slash) - p) >= sizeof(host)) return -1;
    memcpy(host, p, (size_t)((colon ? colon : slash) - p)); host[(colon ? colon : slash) - p] = 0;
    if (colon) port = atoi(colon + 1);
    memset(&s->to, 0, sizeof(s->to)); s->to.sin_family = AF_INET; s->to.sin_port = htons((unsigned short)port);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, host, &s->to.sin_addr) != 1) return -1;
    snprintf(s->path, sizeof(s->path), "%.*s", (int)(end - slash), slash == end ? "/" : slash);
    return 0;
}
static void subscribe(int fd, int service, const char *head, int unsubscribe) {
    char sid[64], text[512], extra[160]; int k, free_slot = -1, seconds = 1800; subscription *s = NULL;
    header(head, "SID", sid, sizeof(sid));
    for (k = 0; k < MAX_SUBS; ++k) {
        if (sid[0] && !strcmp(g_subs[k].sid, sid)) s = &g_subs[k];
        if ((!g_subs[k].sid[0] || g_subs[k].expires < time(NULL)) && free_slot < 0) free_slot = k;
    }
    if (unsubscribe) { if (s) s->sid[0] = 0; reply(fd, s ? "200 OK" : "412 Precondition Failed", NULL, NULL); return; }
    if (!header(head, "TIMEOUT", text, sizeof(text)) && !strncasecmp(text, "Second-", 7) && atoi(text + 7) > 0) seconds = atoi(text + 7);
    if (seconds > 7200) seconds = 7200;
    if (sid[0]) { /* renewal */
        if (!s) { reply(fd, "412 Precondition Failed", NULL, NULL); return; }
    } else {
        subscription fresh; memset(&fresh, 0, sizeof(fresh));
        if (header(head, "CALLBACK", text, sizeof(text)) || callback(text, &fresh)) { reply(fd, "412 Precondition Failed", NULL, NULL); return; }
        if (free_slot < 0) { reply(fd, "503 Service Unavailable", NULL, NULL); return; }
        s = &g_subs[free_slot]; *s = fresh; s->service = service;
        snprintf(s->sid, sizeof(s->sid), "uuid:%08x-%04x-4000-8000-%08x%04x", (unsigned)rand(), (unsigned)rand() & 0xffff, (unsigned)rand(), (unsigned)rand() & 0xffff);
    }
    s->expires = time(NULL) + seconds;
    snprintf(extra, sizeof(extra), "SID: %s\r\nTIMEOUT: Second-%d\r\n", s->sid, seconds);
    reply(fd, "200 OK", extra, NULL);
    if (!sid[0]) notify_one(s); /* the initial event, after the reply */
}

/* ---------- SOAP actions ---------- */
static void soap(int fd, int service, const char *action, const char *body) {
    static char out[12288], value[8192];
    char a[24], b[24], uri[2400], resp[12800]; airtizen_playback_state p;
    out[0] = 0;
    airtizen_playback_snapshot(&p);
    if (service == AVT && !strcmp(action, "SetAVTransportURI")) {
        if (arg(body, "CurrentURI", value, 2049)) { fault(fd, 402, "Invalid Args"); return; }
        unescape(value);
        if (strncmp(value, "http://", 7) && strncmp(value, "https://", 8)) { fault(fd, 714, "Illegal MIME-type"); return; }
        memcpy(g_uri, value, strlen(value) + 1); /* arg() capped it at 2048 */
        if (arg(body, "CurrentURIMetaData", g_meta, sizeof(g_meta))) g_meta[0] = 0;
        if (ours(&p) && start_playback()) { fault(fd, 716, "Resource not found"); return; } /* a new item while playing: switch now */
        if (!ours(&p)) g_generation = 0;
    } else if (service == AVT && !strcmp(action, "Play")) {
        if (ours(&p)) airtizen_playback_rate(1);
        else if (!g_uri[0]) { fault(fd, 701, "Transition not available"); return; }
        else if (start_playback()) { fault(fd, 716, "Resource not found"); return; }
    } else if (service == AVT && !strcmp(action, "Pause")) {
        if (!ours(&p)) { fault(fd, 701, "Transition not available"); return; }
        airtizen_playback_rate(0);
    } else if (service == AVT && !strcmp(action, "Stop")) {
        if (ours(&p)) airtizen_playback_stop();
        g_generation = 0;
    } else if (service == AVT && !strcmp(action, "Seek")) {
        double target;
        arg(body, "Unit", a, sizeof(a)); arg(body, "Target", value, 64);
        if (strcmp(a, "REL_TIME") && strcmp(a, "ABS_TIME")) { fault(fd, 710, "Seek mode not supported"); return; }
        if ((target = parse_hms(value)) < 0) { fault(fd, 711, "Illegal seek target"); return; }
        if (!ours(&p) || airtizen_playback_seek(target)) { fault(fd, 701, "Transition not available"); return; }
    } else if (service == AVT && !strcmp(action, "GetTransportInfo")) {
        snprintf(out, sizeof(out), "<CurrentTransportState>%s</CurrentTransportState><CurrentTransportStatus>OK</CurrentTransportStatus><CurrentSpeed>1</CurrentSpeed>", transport(&p));
    } else if (service == AVT && !strcmp(action, "GetPositionInfo")) {
        hms(ours(&p) ? p.duration : 0, a, sizeof(a)); hms(ours(&p) ? p.position : 0, b, sizeof(b)); escape(g_uri, uri, sizeof(uri));
        snprintf(out, sizeof(out), "<Track>%d</Track><TrackDuration>%s</TrackDuration><TrackMetaData>%s</TrackMetaData><TrackURI>%s</TrackURI>"
            "<RelTime>%s</RelTime><AbsTime>%s</AbsTime><RelCount>2147483647</RelCount><AbsCount>2147483647</AbsCount>",
            g_uri[0] ? 1 : 0, a, g_meta[0] ? g_meta : "NOT_IMPLEMENTED", uri, b, b);
    } else if (service == AVT && !strcmp(action, "GetMediaInfo")) {
        hms(ours(&p) ? p.duration : 0, a, sizeof(a)); escape(g_uri, uri, sizeof(uri));
        snprintf(out, sizeof(out), "<NrTracks>%d</NrTracks><MediaDuration>%s</MediaDuration><CurrentURI>%s</CurrentURI><CurrentURIMetaData>%s</CurrentURIMetaData>"
            "<NextURI></NextURI><NextURIMetaData></NextURIMetaData><PlayMedium>NETWORK</PlayMedium><RecordMedium>NOT_IMPLEMENTED</RecordMedium>"
            "<WriteStatus>NOT_IMPLEMENTED</WriteStatus>", g_uri[0] ? 1 : 0, a, uri, g_meta);
    } else if (service == AVT && !strcmp(action, "GetDeviceCapabilities")) {
        snprintf(out, sizeof(out), "<PlayMedia>NETWORK</PlayMedia><RecMedia>NOT_IMPLEMENTED</RecMedia><RecQualityModes>NOT_IMPLEMENTED</RecQualityModes>");
    } else if (service == AVT && !strcmp(action, "GetTransportSettings")) {
        snprintf(out, sizeof(out), "<PlayMode>NORMAL</PlayMode><RecQualityMode>NOT_IMPLEMENTED</RecQualityMode>");
    } else if (service == AVT && !strcmp(action, "GetCurrentTransportActions")) {
        snprintf(out, sizeof(out), "<Actions>%s</Actions>", actions(transport(&p)));
    } else if (service == RCS && !strcmp(action, "GetVolume")) {
        snprintf(out, sizeof(out), "<CurrentVolume>%d</CurrentVolume>", g_volume);
    } else if (service == RCS && !strcmp(action, "SetVolume")) {
        /* shortcut: the value is kept and reported, the TV remote sets the loudness; apply it to the player if senders' sliders matter. */
        int v; char *end;
        arg(body, "DesiredVolume", a, sizeof(a)); v = (int)strtol(a, &end, 10);
        if (!a[0] || *end || v < 0 || v > 100) { fault(fd, 402, "Invalid Args"); return; }
        g_volume = v; notify(RCS);
    } else if (service == RCS && !strcmp(action, "GetMute")) {
        snprintf(out, sizeof(out), "<CurrentMute>%d</CurrentMute>", g_mute);
    } else if (service == RCS && !strcmp(action, "SetMute")) {
        arg(body, "DesiredMute", a, sizeof(a)); g_mute = !strcmp(a, "1") || !strcasecmp(a, "true"); notify(RCS);
    } else if (service == CMS && !strcmp(action, "GetProtocolInfo")) {
        snprintf(out, sizeof(out), "<Source></Source><Sink>%s</Sink>", SINK);
    } else if (service == CMS && !strcmp(action, "GetCurrentConnectionIDs")) {
        snprintf(out, sizeof(out), "<ConnectionIDs>0</ConnectionIDs>");
    } else if (service == CMS && !strcmp(action, "GetCurrentConnectionInfo")) {
        snprintf(out, sizeof(out), "<RcsID>0</RcsID><AVTransportID>0</AVTransportID><ProtocolInfo></ProtocolInfo><PeerConnectionManager></PeerConnectionManager>"
            "<PeerConnectionID>-1</PeerConnectionID><Direction>Input</Direction><Status>OK</Status>");
    } else { fault(fd, 401, "Invalid Action"); return; }
    snprintf(resp, sizeof(resp), "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%sResponse xmlns:u=\"urn:schemas-upnp-org:service:%s:1\">%s</u:%sResponse>"
        "</s:Body></s:Envelope>", action, SERVICE[service], out, action);
    reply(fd, "200 OK", "EXT:\r\n", resp);
}

static void serve(int fd) {
    static char req[20480], page[16384];
    char method[16], path[128], value[160]; size_t have = 0; long length = 0; char *body = NULL; int k, service = -1;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (have < sizeof(req) - 1) {
        ssize_t n = recv(fd, req + have, sizeof(req) - 1 - have, 0);
        if (n <= 0) break;
        have += (size_t)n; req[have] = 0;
        if (!body && (body = strstr(req, "\r\n\r\n"))) {
            *body = 0; body += 4;
            if (!header(req, "Content-Length", value, sizeof(value))) length = atol(value);
        }
        if (body && (long)(have - (size_t)(body - req)) >= length) break;
    }
    req[have] = 0;
    if (!body || length < 0 || (long)(have - (size_t)(body - req)) < length || sscanf(req, "%15s %127s", method, path) != 2) { reply(fd, "400 Bad Request", NULL, NULL); return; }
    for (k = 0; k < SERVICES; ++k) {
        size_t len = strlen(SERVICE[k]);
        if (!strncmp(path, "/dlna/", 6) && !strncmp(path + 6, SERVICE[k], len)) { service = k; break; }
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/dlna/device.xml")) { device_xml(page, sizeof(page)); reply(fd, "200 OK", NULL, page); }
    else if (!strcmp(method, "GET") && service >= 0 && !strcmp(path + 6 + strlen(SERVICE[service]), ".xml")) { scpd(service, page, sizeof(page)); reply(fd, "200 OK", NULL, page); }
    else if (!strcmp(method, "POST") && service >= 0 && !strcmp(path + 6 + strlen(SERVICE[service]), "/control")) {
        char *hash;
        if (header(req, "SOAPACTION", value, sizeof(value)) || !(hash = strchr(value, '#'))) { fault(fd, 401, "Invalid Action"); return; }
        soap(fd, service, hash + 1, body);
    } else if ((!strcmp(method, "SUBSCRIBE") || !strcmp(method, "UNSUBSCRIBE")) && service >= 0 && !strcmp(path + 6 + strlen(SERVICE[service]), "/event"))
        subscribe(fd, service, req, method[0] == 'U');
    else reply(fd, "404 Not Found", NULL, NULL);
}

/* ---------- SSDP ---------- */
static const char *target(int k, char *out, size_t n) {
    if (k == 0) snprintf(out, n, "upnp:rootdevice");
    else if (k == 1) snprintf(out, n, "%s", g_udn);
    else if (k == 2) snprintf(out, n, "urn:schemas-upnp-org:device:MediaRenderer:1");
    else snprintf(out, n, "urn:schemas-upnp-org:service:%s:1", SERVICE[k - 3]);
    return out;
}
static void usn(int k, const char *nt, char *out, size_t n) { if (k == 1) snprintf(out, n, "%s", g_udn); else snprintf(out, n, "%s::%s", g_udn, nt); }
static void advertise(const char *nts) {
    struct sockaddr_in to; char nt[96], id[160], msg[640], host[32]; int k, n;
    memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(DLNA_SSDP_PORT); inet_pton(AF_INET, SSDP_GROUP, &to.sin_addr);
    inet_ntop(AF_INET, &g_addr, host, sizeof(host));
    for (k = 0; k < 3 + SERVICES; ++k) {
        target(k, nt, sizeof(nt)); usn(k, nt, id, sizeof(id));
        n = snprintf(msg, sizeof(msg), "NOTIFY * HTTP/1.1\r\nHOST: " SSDP_GROUP ":1900\r\nCACHE-CONTROL: max-age=1800\r\nLOCATION: http://%s:%d/dlna/device.xml\r\n"
            "NT: %s\r\nNTS: %s\r\nSERVER: " SERVER "\r\nUSN: %s\r\n\r\n", host, g_port, nt, nts, id);
        sendto(g_ssdp, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
    }
}
static void search(void) {
    char packet[1536], st[128], nt[96], id[160], msg[640], host[32]; struct sockaddr_in from; socklen_t len = sizeof(from); int k, n;
    ssize_t got = recvfrom(g_ssdp, packet, sizeof(packet) - 1, 0, (struct sockaddr *)&from, &len);
    if (got <= 0) return;
    packet[got] = 0;
    if (strncmp(packet, "M-SEARCH * HTTP/1.1\r\n", 21) || !strstr(packet, "ssdp:discover") || header(packet, "ST", st, sizeof(st))) return;
    inet_ntop(AF_INET, &g_addr, host, sizeof(host));
    for (k = 0; k < 3 + SERVICES; ++k) {
        target(k, nt, sizeof(nt));
        if (strcmp(st, "ssdp:all") && strcmp(st, nt)) continue;
        usn(k, nt, id, sizeof(id));
        n = snprintf(msg, sizeof(msg), "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=1800\r\nEXT:\r\nLOCATION: http://%s:%d/dlna/device.xml\r\n"
            "SERVER: " SERVER "\r\nST: %s\r\nUSN: %s\r\n\r\n", host, g_port, nt, id);
        sendto(g_ssdp, msg, (size_t)n, 0, (struct sockaddr *)&from, len);
    }
}

static void *loop(void *unused) {
    time_t next = 0; int burst = 3; (void)unused;
    for (;;) {
        fd_set r; struct timeval tv = { 0, 500000 }; int top = g_stop[0]; time_t now = time(NULL);
        airtizen_playback_state p; const char *state;
        if (now >= next) { advertise("ssdp:alive"); next = now + (burst > 0 ? (--burst, 2) : g_listening ? 600 : 30); }
        airtizen_playback_snapshot(&p); state = transport(&p);
        if (strcmp(state, g_state)) { snprintf(g_state, sizeof(g_state), "%s", state); notify(AVT); }
        FD_ZERO(&r); FD_SET(g_stop[0], &r); FD_SET(g_http, &r); FD_SET(g_ssdp, &r);
        if (g_http > top) top = g_http;
        if (g_ssdp > top) top = g_ssdp;
        if (select(top + 1, &r, NULL, NULL, &tv) < 0) { if (errno == EINTR) continue; break; }
        if (FD_ISSET(g_stop[0], &r)) break;
        if (FD_ISSET(g_ssdp, &r)) search();
        if (FD_ISSET(g_http, &r)) { int c = accept(g_http, NULL, NULL); if (c >= 0) { serve(c); close(c); } }
    }
    advertise("ssdp:byebye");
    return NULL;
}

static int ssdp_socket(int port) {
    struct sockaddr_in a; int yes = 1, ttl = 4, fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)); /* PPAPI: before bind */
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a))) { close(fd); return -1; }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &g_addr, sizeof(g_addr));
    return fd;
}
int airtizen_dlna_start(struct in_addr address) {
    struct sockaddr_in a; struct ip_mreq m; int yes = 1, k; char name[96], id[32];
    pthread_mutex_lock(&g_lock);
    if (g_running) { pthread_mutex_unlock(&g_lock); return 0; }
    g_addr = address;
    airtizen_mdns_identity(name, sizeof(name), id, sizeof(id));
    snprintf(g_udn, sizeof(g_udn), "uuid:61697274-697a-656e-8000-%.12s", strlen(id) == 12 ? id : "000000000001");
    srand((unsigned)time(NULL) ^ (unsigned)address.s_addr);
    g_listening = 1;
    if ((g_ssdp = ssdp_socket(DLNA_SSDP_PORT)) < 0) {
        /* Port 1900 held without SO_REUSEADDR (the TV's own renderer): no searches
         * reach us, so advertise every 30 s from any port instead. */
        g_listening = 0;
        if ((g_ssdp = ssdp_socket(0)) < 0) goto failed;
        airtizen_core_note("DLNA: SSDP port 1900 busy, advertising only");
    } else {
        memset(&m, 0, sizeof(m)); inet_pton(AF_INET, SSDP_GROUP, &m.imr_multiaddr); m.imr_interface = g_addr;
        if (setsockopt(g_ssdp, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m))) airtizen_core_note("DLNA: SSDP group join failed");
    }
    if ((g_http = socket(AF_INET, SOCK_STREAM, 0)) < 0) goto failed;
    setsockopt(g_http, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    for (k = 0; k < 16; ++k) {
        memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)(DLNA_HTTP_PORT + k)); a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (!bind(g_http, (struct sockaddr *)&a, sizeof(a))) break;
    }
    if (k == 16 || listen(g_http, 8) || pipe(g_stop)) goto failed;
    g_port = DLNA_HTTP_PORT + k; g_state[0] = 0;
    if (pthread_create(&g_thread, NULL, loop, NULL)) goto failed;
    g_running = 1;
    pthread_mutex_unlock(&g_lock);
    return 0;
failed:
    if (g_ssdp >= 0) close(g_ssdp);
    if (g_http >= 0) close(g_http);
    if (g_stop[0] >= 0) { close(g_stop[0]); close(g_stop[1]); }
    g_ssdp = g_http = g_stop[0] = g_stop[1] = -1; g_port = 0;
    pthread_mutex_unlock(&g_lock);
    return -1;
}
void airtizen_dlna_stop(void) {
    char stop = 1;
    pthread_mutex_lock(&g_lock);
    if (g_running) {
        (void)!write(g_stop[1], &stop, 1); pthread_join(g_thread, NULL);
        close(g_ssdp); close(g_http); close(g_stop[0]); close(g_stop[1]);
        g_ssdp = g_http = g_stop[0] = g_stop[1] = -1; g_port = 0; g_running = 0;
        memset(g_subs, 0, sizeof(g_subs));
    }
    pthread_mutex_unlock(&g_lock);
}
int airtizen_dlna_port(void) { int port; pthread_mutex_lock(&g_lock); port = g_running ? g_port : 0; pthread_mutex_unlock(&g_lock); return port; }
