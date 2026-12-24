#include "airtizen_control_http.h"
#include "airtizen_runtime.h"
#include "airtizen_eq.h"
#include "airtizen_bitstream.h"
#include "airtizen_govee.h"
#include "airtizen_wled.h"
#include "airtizen_snapcast.h"
#include "airtizen_core.h"
#include "airtizen_mqtt.h"
#include "airtizen_tls.h"
#include "airtizen_testsignal.h"
#include "airtizen_json.h"
#include "airtizen_phone.h"
#include "airtizen_mdns.h"
#include "airtizen_hls.h"
#include "airtizen_dacp.h"
#include "airtizen_video.h"
#include "airtizen_playback.h"
#include "airtizen_photo.h"
#include "airtizen_metadata.h"
#include <math.h>
#include <ctype.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static pthread_t g_thread;
static int g_started, g_server_fd = -1, g_lan_fd = -1, g_stop[2] = {-1, -1};
static unsigned short g_port;
static char g_token[65];
/* Only the single HTTP worker uses this value; reset for each connection. */
static const char *g_response_origin = "null";
int airtizen_control_http_set_token(const char *token){
    size_t i;if(g_started || !token || strlen(token)!=64)return -1;
    for(i=0;i<64;++i)if(!((token[i]>='0' && token[i]<='9') || (token[i]>='a' && token[i]<='f')))return -1;
    memcpy(g_token,token,65);return 0;
}
static int token_equal(const char *value){
    size_t i;unsigned different=0;if(!g_token[0] || !value || strlen(value)!=64)return 0;
    for(i=0;i<64;++i)different|=(unsigned char)value[i]^(unsigned char)g_token[i];return different==0;
}
/* nacl_io does not implement SO_RCVTIMEO/SO_SNDTIMEO. Bound I/O with select. */
static int wait_socket(int fd,int writing) {
    fd_set set;struct timeval timeout={1,0};int result;
    do {
        FD_ZERO(&set);FD_SET(fd,&set);timeout.tv_sec=1;timeout.tv_usec=0;
        result=select(fd+1,writing?NULL:&set,writing?&set:NULL,NULL,&timeout);
    } while(result<0 && errno==EINTR);
    return result>0?0:-1;
}
static int send_all(int fd, const char *data, size_t length) {
    while (length) {
        ssize_t n;
        if(wait_socket(fd,1))return -1;
        n = send(fd, data, length>16384?16384:length, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        data += n; length -= (size_t)n;
    }
    return 0;
}
static void respond_bytes(int fd,const char *status,const char *type,const void *body,size_t size,unsigned generation) {
    char header[1024];
    /* The LAN interface (empty origin) answers no cross-origin request. */
    int n=g_response_origin[0]?snprintf(header,sizeof(header),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
        "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: X-AirTizen-Control\r\n"
        "Access-Control-Expose-Headers: X-AirTizen-Generation\r\n"
        "X-AirTizen-Generation: %u\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\nContent-Length: %zu\r\n\r\n",status,type,g_response_origin,generation,size)
        :snprintf(header,sizeof(header),"HTTP/1.1 %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        "Referrer-Policy: no-referrer\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",status,type,size);
    if(n>0 && (size_t)n<sizeof(header) && send_all(fd,header,(size_t)n)==0 && size)
        send_all(fd,body,size);
}
static void respond(int fd,const char *status,const char *body) {
    respond_bytes(fd,status,"application/json; charset=utf-8",body,strlen(body),0);
}
static void handle_client(int fd, int lan) {
    char req[4096], method[16], path[256], version[16], expected_host[64];
    char *end, *line, *next;
    size_t used = 0;
    int dlna = 0, transition = 0, mqtt = 0, peq = 0, test_signal = 0, logging = 0, eq_settings = 0, output = 0, lights = 0, wled = 0, snapcast = 0, control = 0, control_seen=0, query_auth=0, host = 0, origin = 0, length_seen = 0, discovery_profile;
    int playback_report=0;unsigned report_generation=0;double report_position=0,report_duration=0;int report_ready=0,report_failed=0,report_ended=0;
    int photo=0,photo_report=0,photo_failed=0;unsigned photo_generation=0;
    int artwork=0;unsigned artwork_version=0;
    int remote_command=0,rename=0;
    int phone=0,remote_ok=0;long body_limit=0,content_length=0;char *body=NULL;
    int status_lite=0;int share_hls=0;unsigned share_generation=0;char share_name[24];
    int hls_manifest=0,hls_init=0,hls_segment=0;unsigned hls_generation=0;unsigned long long hls_first=0,hls_last=0;
    int media_init=0,media_segment=0;uint64_t media_sequence=0;
    int audio_state=0,audio_init=0,audio_segment=0,audio_variant=0;unsigned audio_generation=0;unsigned long long audio_sequence=0;
    struct timeval timeout = {1, 0};
    g_response_origin = "null";
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    req[0] = 0;
    while (!(end = strstr(req, "\r\n\r\n"))) {
        ssize_t n;
        if (used == sizeof(req) - 1) { respond(fd, "431 Request Header Fields Too Large", "{\"ok\":false}"); return; }
        if(wait_socket(fd,0)){respond(fd,"408 Request Timeout","{\"ok\":false}");return;}
        n = recv(fd, req + used, sizeof(req) - 1 - used, 0);
        if (n <= 0) { respond(fd, "408 Request Timeout", "{\"ok\":false}"); return; }
        if (memchr(req + used, 0, (size_t)n)) { respond(fd, "400 Bad Request", "{\"ok\":false}"); return; }
        used += (size_t)n; req[used] = 0;
    }
    line = strstr(req, "\r\n");
    *line = 0;
    {
        char extra;
        if (sscanf(req, "%15s %255s %15s %c", method, path, version, &extra) != 3 ||
            (strcmp(version, "HTTP/1.1") && strcmp(version, "HTTP/1.0"))) {
            respond(fd, "400 Bad Request", "{\"ok\":false}"); return;
        }
    }
    if(lan){
        /* Phones: the remote page is public, everything else needs the pairing token. */
        char *key=strstr(path,"?key=");
        g_response_origin="";
        if(!strcmp(method,"GET") && (!strcmp(path,"/phone") || !strcmp(path,"/phone/"))){
            char *page=NULL;size_t n=airtizen_phone_copy_page(&page);
            if(n)respond_bytes(fd,"200 OK","text/html; charset=utf-8",page,n,0);else respond(fd,"404 Not Found","{\"ok\":false}");
            free(page);return;
        }
        if(!strcmp(method,"POST") && !strncmp(path,"/phone/login/",13)){
            /* A computer: the code the TV shows, for the pairing token. */
            char token[33], json[96]; int wait_s, rc = airtizen_phone_login(path + 13, token, sizeof(token), &wait_s);
            if (!rc) { snprintf(json, sizeof(json), "{\"ok\":true,\"token\":\"%s\"}", token); respond(fd, "200 OK", json); memset(json, 0, sizeof(json)); }
            else if (rc == -2) { snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"try_later\",\"seconds\":%d}", wait_s); respond(fd, "429 Too Many Requests", json); }
            else respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"wrong_code\"}");
            memset(token, 0, sizeof(token)); return;
        }
        if(key && !strncmp(path,"/artwork/",9)){remote_ok=airtizen_phone_token_ok(key+5);*key=0;}
        if(!((!strcmp(method,"GET") && (!strcmp(path,"/status") || !strcmp(path,"/status?lite=1") || !strcmp(path,"/phone/ui") || !strncmp(path,"/artwork/",9)))
             || (!strcmp(method,"POST") && (!strncmp(path,"/phone/click/",13) || !strcmp(path,"/phone/plot") || !strncmp(path,"/remote/",8))))){
            respond(fd,"404 Not Found","{\"ok\":false,\"error\":\"not_found\"}");return;
        }
        if(!strcmp(path,"/phone/plot"))body_limit=16384;
    }
    else if(!strcmp(method,"POST"))body_limit=!strcmp(path,"/phone/page")?131072:!strcmp(path,"/phone/tls")?8192:!strcmp(path,"/phone/ui")?32768:!strcmp(path,"/mqtt")?512:!strcmp(path,"/peq")?2048:0;
    if(g_token[0] && !lan){
        char *auth=strstr(path,"?token=");if(!auth)auth=strstr(path,"&token=");
        if(auth){query_auth=token_equal(auth+7);*auth=0;}
    }
    if(!strncmp(path,"/playback/report?",17)) {
        int parsed=0;
        playback_report=sscanf(path,"/playback/report?generation=%u&position=%lf&duration=%lf&ready=%d&failed=%d%n",&report_generation,&report_position,&report_duration,&report_ready,&report_failed,&parsed)==5;
        if(playback_report && path[parsed]) {
            int tail=0;playback_report=sscanf(path+parsed,"&ended=%d%n",&report_ended,&tail)==1 && !path[parsed+tail];
        }
        playback_report=playback_report && (report_ready==0 || report_ready==1) && (report_failed==0 || report_failed==1) && (report_ended==0 || report_ended==1);
    }
    { int parsed=0;artwork=sscanf(path,"/artwork/%u%n",&artwork_version,&parsed)==1 && !path[parsed]; }
    {int parsed=0;photo=sscanf(path,"/photo/%u%n",&photo_generation,&parsed)==1 && !path[parsed];}
    {int parsed=0;photo_report=sscanf(path,"/photo/report?generation=%u&failed=%d%n",&photo_generation,&photo_failed,&parsed)==2 && !path[parsed] && (photo_failed==0 || photo_failed==1);}
    hls_manifest=!strcmp(path,"/video/live.m3u8");
    {int parsed=0;share_hls=sscanf(path,"/hls/%u/%19[0-9a-z.]%n",&share_generation,share_name,&parsed)==2 && !path[parsed];}
    {int parsed=0;hls_segment=sscanf(path,"/video/hls/%u/%llu/%llu%n",&hls_generation,&hls_first,&hls_last,&parsed)==3 && !path[parsed];}
    {int parsed=0;hls_init=sscanf(path,"/video/hls/%u/init%n",&hls_generation,&parsed)==1 && parsed>0 && !path[parsed];}
    media_init=!strcmp(path,"/video/init");
    {unsigned g=0;long long position=-1;int parsed=0;
     audio_state=!strcmp(path,"/audio/state");
     if(sscanf(path,"/audio/state?generation=%u&position=%lld%n",&g,&position,&parsed)==2 && !path[parsed]){audio_state=1;airtizen_bitstream_position(g,position);}}
    audio_variant=!strncmp(path,"/audio/variant/",15) && path[15]>='0' && path[15]<='2' && !path[16];
    /* The generation is in the path: no response header needed to tell streams apart. */
    {int parsed=0;audio_init=sscanf(path,"/audio/init/%u%n",&audio_generation,&parsed)==1 && !path[parsed] && path[12]>='0' && path[12]<='9';}
    {int parsed=0;audio_segment=sscanf(path,"/audio/segment/%u/%llu%n",&audio_generation,&audio_sequence,&parsed)==2 && !path[parsed] && path[15]>='0' && path[15]<='9';}
    if(!strncmp(path,"/video/segment/",15)) {
        const char *digit=path+15;char *tail;
        while(*digit>='0' && *digit<='9')++digit;
        if(digit!=path+15 && !*digit) {
            errno=0;media_sequence=strtoull(path+15,&tail,10);media_segment=errno==0 && !*tail;
        }
    }
    snprintf(expected_host, sizeof(expected_host), "127.0.0.1:%u", g_port);
    for (line += 2; line < end; line = next + 2) {
        char *colon, *value;
        next = strstr(line, "\r\n");
        if (!next) break;
        *next = 0; colon = strchr(line, ':');
        if (!colon) { respond(fd, "400 Bad Request", "{\"ok\":false}"); return; }
        *colon = 0; value = colon + 1;
        while (*value == ' ' || *value == '\t') ++value;
        if (lan && (!strcasecmp(line, "Host") || !strcasecmp(line, "Origin") || !strcasecmp(line, "X-AirTizen-Control"))) continue;
        if (lan && !strcasecmp(line, "X-AirTizen-Remote")) { remote_ok = airtizen_phone_token_ok(value); continue; }
        if (!strcasecmp(line, "Host")) {
            if (host || strcmp(value, expected_host)) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"invalid_host\"}"); return; }
            host = 1;
        } else if (!strcasecmp(line, "Origin")) {
            /* Legacy TV WebKit serializes a local WGT origin as file:// on
             * POST. Permit that exact literal only with nonce authentication;
             * never trust file origins in the host's header-only test mode. */
            if (origin || (strcmp(value, "null") && !(g_token[0] && !strcmp(value, "file://")))) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"invalid_origin\"}"); return; }
            if (!strcmp(value, "file://")) g_response_origin = "file://";
            origin = 1;
        } else if (!strcasecmp(line, "X-AirTizen-Control")) {
            if(control_seen++){respond(fd,"400 Bad Request","{\"ok\":false}");return;}
            control=g_token[0]?token_equal(value):!strcmp(value,"1");
        }
        else if (!strcasecmp(line, "Content-Length")) {
            char *tail; content_length = strtol(value, &tail, 10);
            if (length_seen || *tail || content_length < 0 || content_length > body_limit) { respond(fd, "413 Content Too Large", "{\"ok\":false}"); return; }
            length_seen = 1;
        } else if (!strcasecmp(line, "Transfer-Encoding")) { respond(fd, "400 Bad Request", "{\"ok\":false}"); return; }
    }
    if (lan) {
        if (!remote_ok) { respond(fd, "401 Unauthorized", "{\"ok\":false,\"error\":\"pairing_required\"}"); return; }
        control = 1; host = 1;
    }
    if (!host) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"missing_host\"}"); return; }
    if(!strcmp(method,"OPTIONS")){respond(fd,"204 No Content","");return;}
    if(g_token[0] && !control && !query_auth){respond(fd,"403 Forbidden","{\"ok\":false,\"error\":\"unauthorized\"}");return;}
    discovery_profile = !strcmp(path, "/discovery/native") || !strcmp(path, "/discovery/uxplay-test");
    eq_settings = !strncmp(path, "/eq/", 4);
    output = !strncmp(path, "/output/", 8);
    lights = !strcmp(path, "/lights") || !strncmp(path, "/lights/", 8);
    wled = !strcmp(path, "/wled") || !strncmp(path, "/wled/", 6);
    snapcast = !strcmp(path, "/snapcast") || !strncmp(path, "/snapcast/", 10);
    logging = !strcmp(path, "/logging/0") || !strcmp(path, "/logging/1");
    dlna = !strcmp(path, "/dlna/0") || !strcmp(path, "/dlna/1");
    transition = !strcmp(path, "/transition/off") || !strcmp(path, "/transition/gapless") || !strcmp(path, "/transition/fade");
    status_lite = !strcmp(path, "/status?lite=1");
    if (status_lite) path[7] = 0;
    remote_command = !strncmp(path, "/remote/", 8);
    phone = !strncmp(path, "/phone/", 7);
    mqtt = !strcmp(path, "/mqtt");
    peq = !strcmp(path, "/peq");
    test_signal = !strncmp(path, "/test/", 6);
    rename = !strncmp(path, "/name/", 6);
    if (!output && !lights && !wled && !snapcast && !phone && !mqtt && !peq && !test_signal && !remote_command && !rename && !share_hls && !eq_settings && !logging && !dlna && !transition && !photo && !photo_report && !artwork && !playback_report && !media_init && !media_segment && !audio_state && !audio_variant && !audio_init && !audio_segment && !hls_manifest && !hls_init && !hls_segment && !discovery_profile && strcmp(path, "/status") && strcmp(path, "/start") && strcmp(path, "/stop")) {
        respond(fd, "404 Not Found", "{\"ok\":false,\"error\":\"not_found\"}"); return;
    }
    if (phone || mqtt || peq) {
        char out[1024];
        if (content_length > 0) {
            size_t have = used - (size_t)(end + 4 - req);
            if (have > (size_t)content_length) have = (size_t)content_length;
            if (!(body = malloc((size_t)content_length + 1))) { respond(fd, "503 Service Unavailable", "{\"ok\":false}"); return; }
            memcpy(body, end + 4, have);
            while (have < (size_t)content_length) {
                ssize_t n;
                if (wait_socket(fd, 0) || (n = recv(fd, body + have, (size_t)content_length - have, 0)) <= 0) { free(body); respond(fd, "408 Request Timeout", "{\"ok\":false}"); return; }
                have += (size_t)n;
            }
            body[content_length] = 0;
        }
        if (peq) {
            /* Parametric EQ points: up to 32 do not fit in a path. */
            if (!control) respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}");
            else if (strcmp(method, "POST")) respond(fd, "405 Method Not Allowed", "{\"ok\":false}");
            else if (!body || airtizen_eq_set_peq(body)) respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_peq\"}");
            else respond(fd, "200 OK", airtizen_eq_active() ? "{\"ok\":true,\"eq\":\"active\"}" : "{\"ok\":true,\"eq\":\"bypass\"}");
            free(body);
            return;
        }
        if (mqtt) {
            /* MQTT settings in the body (the password stays out of the path and the logs). */
            if (!control) respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}");
            else if (!strcmp(method, "POST") && (!body || airtizen_mqtt_set(body, (size_t)content_length))) respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_mqtt\"}");
            else if (strcmp(method, "POST") && strcmp(method, "GET")) respond(fd, "405 Method Not Allowed", "{\"ok\":false}");
            else { airtizen_mqtt_json(out, sizeof(out)); respond(fd, "200 OK", out); }
            if (body) { memset(body, 0, (size_t)content_length); free(body); }
            return;
        }
        if (lan && !strcmp(path, "/phone/ui")) {
            char *ui = NULL; size_t n = airtizen_phone_copy_ui(&ui);
            if (n) respond_bytes(fd, "200 OK", "application/json; charset=utf-8", ui, n, 0); else respond(fd, "503 Service Unavailable", "{\"ok\":false,\"error\":\"tv_page_not_ready\"}");
            free(ui);
        } else if (lan && !strcmp(path, "/phone/plot")) respond(fd, body && !airtizen_phone_set_plot(body, (size_t)content_length) ? "200 OK" : "400 Bad Request", "{\"ok\":true}");
        else if (lan) respond(fd, airtizen_phone_click(path + 13) ? "400 Bad Request" : "200 OK", "{\"ok\":true}");
        else if (!control) respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}");
        else if (!strcmp(method, "POST") && !strncmp(path, "/phone/token/", 13)) {
            struct in_addr address; char ip[16] = "";
            if (airtizen_phone_set_token(path + 13)) { respond(fd, "400 Bad Request", "{\"ok\":false}"); free(body); return; }
            if (!airtizen_mdns_address(&address)) inet_ntop(AF_INET, &address, ip, sizeof(ip));
            /* The HTTPS front: on with the first token, with a certificate for the address now. */
            if (!strcmp(path + 13, "0")) airtizen_tls_stop(); /* phone remote off: nothing listens on the LAN */
            else if (g_lan_fd >= 0) airtizen_tls_start((unsigned short)(g_port + 1), (unsigned short)(g_port + 2));
            { char code[7]; airtizen_phone_code(code, sizeof(code));
              snprintf(out, sizeof(out), "{\"ok\":true,\"address\":\"%s\",\"port\":%d,\"lan\":%s,\"scheme\":\"https\",\"code\":\"%s\"}", ip, g_port + 1, airtizen_tls_running() ? "true" : "false", code); }
            respond(fd, "200 OK", out);
        } else if (!strcmp(method, "POST") && !strcmp(path, "/phone/tls")) {
            /* The CA the TV page keeps (or none yet): back comes the one to keep. */
            char *bundle = airtizen_tls_identity(body, body ? (size_t)content_length : 0), *json; size_t n;
            if (!bundle) respond(fd, "503 Service Unavailable", "{\"ok\":false,\"error\":\"tls_unavailable\"}");
            else if (!(json = malloc((n = strlen(bundle) * 2 + 64)))) respond(fd, "503 Service Unavailable", "{\"ok\":false}");
            else { memcpy(json, "{\"ok\":true,\"bundle\":", 20); airtizen_json_quote(json + 20, n - 22, bundle); strcat(json, "}"); respond(fd, "200 OK", json); memset(json, 0, n); free(json); }
            if (bundle) { memset(bundle, 0, strlen(bundle)); free(bundle); }
        } else if (!strcmp(method, "POST") && (!strcmp(path, "/phone/page") || !strcmp(path, "/phone/ui")))
            respond(fd, body && !(path[7] == 'p' ? airtizen_phone_set_page(body, (size_t)content_length) : airtizen_phone_set_ui(body, (size_t)content_length)) ? "200 OK" : "400 Bad Request", "{\"ok\":true}");
        else if (!strcmp(method, "GET") && !strcmp(path, "/phone/plot")) {
            char *plot = NULL; size_t n = airtizen_phone_take_plot(&plot);
            if (n) respond_bytes(fd, "200 OK", "application/json; charset=utf-8", plot, n, 0); else respond(fd, "404 Not Found", "{\"ok\":false}");
            free(plot);
        } else if (!strcmp(method, "GET") && !strcmp(path, "/phone/pending")) { airtizen_phone_pending(out, sizeof(out)); respond(fd, "200 OK", out); }
        else respond(fd, "404 Not Found", "{\"ok\":false,\"error\":\"not_found\"}");
        free(body); return;
    }
    if(!strcmp(method,"GET") && photo){
        uint8_t *body=NULL;char mime[16];size_t size=airtizen_photo_copy(photo_generation,&body,mime);
        if(size)respond_bytes(fd,"200 OK",mime,body,size,photo_generation);else respond(fd,"404 Not Found","{\"ok\":false}");
        free(body);return;
    }
    if(!strcmp(method,"POST") && photo_report){
        if(!control){respond(fd,"403 Forbidden","{\"ok\":false}");return;}
        if(airtizen_photo_report(photo_generation,photo_failed)==0)respond(fd,"200 OK","{\"ok\":true}");else respond(fd,"409 Conflict","{\"ok\":false}");
        return;
    }
    if(!strcmp(method,"GET") && artwork){
        uint8_t *body=NULL;char mime[16];size_t size=airtizen_metadata_copy_artwork(artwork_version,&body,mime);
        if(size)respond_bytes(fd,"200 OK",mime,body,size,artwork_version);
        else respond(fd,"404 Not Found","{\"ok\":false}");
        free(body);return;
    }
    if(!strcmp(method,"POST") && playback_report) {
        if(!control){respond(fd,"403 Forbidden","{\"ok\":false}");return;}
        if(airtizen_playback_report(report_generation,report_position,report_duration,report_ready,report_failed,report_ended)==0)
            respond(fd,"200 OK","{\"ok\":true}");
        else respond(fd,"409 Conflict","{\"ok\":false}");
        return;
    }
    if(!strcmp(method,"GET") && share_hls) {
        /* AirPlay HLS (YouTube) playlists received over FCUP, rewritten with local URLs. */
        char *body=NULL;size_t size=airtizen_hls_copy(share_generation,share_name,g_token,&body);
        if(size)respond_bytes(fd,"200 OK","application/vnd.apple.mpegurl",body,size,share_generation);
        else respond(fd,"404 Not Found","{\"ok\":false}");
        free(body);return;
    }
    if(!strcmp(method,"GET") && hls_manifest) {
        char *body=NULL;size_t size=airtizen_video_hls_manifest(g_token,&body);
        if(size)respond_bytes(fd,"200 OK","application/vnd.apple.mpegurl",body,size,0);
        else respond(fd,"503 Service Unavailable","{\"ok\":false}");
        free(body);return;
    }
    if(!strcmp(method,"GET") && hls_segment) {
        uint8_t *body=NULL;size_t size=airtizen_video_hls_segment(hls_generation,hls_first,hls_last,&body);
        if(size)respond_bytes(fd,"200 OK","video/mp4",body,size,hls_generation);
        else respond(fd,"410 Gone","{\"ok\":false}");
        free(body);return;
    }
    /* Dolby Digital / DTS for the page's media player (MSE). */
    if(!strcmp(method,"GET") && audio_state) {
        char json[256],mime[48];unsigned generation;unsigned long long start,latest;
        int ok=airtizen_bitstream_stream(&generation,&start,&latest,mime,sizeof(mime));
        snprintf(json,sizeof(json),"{\"available\":%s,\"generation\":%u,\"start\":%llu,\"latest\":%llu,\"codec\":\"%s\"}",ok?"true":"false",generation,start,latest,ok?mime:"");
        respond(fd,"200 OK",json);return;
    }
    if(!strcmp(method,"POST") && audio_variant) {
        if(!control){respond(fd,"403 Forbidden","{\"ok\":false,\"error\":\"control_header_required\"}");return;}
        airtizen_bitstream_variant(path[15]-'0');respond(fd,"200 OK","{\"ok\":true}");return;
    }
    if(!strcmp(method,"GET") && (audio_init || audio_segment)) {
        uint8_t *body=NULL;unsigned generation=0;
        size_t size=airtizen_bitstream_copy(audio_init,audio_sequence,&body,&generation);
        if(generation!=audio_generation)size=0;
        if(size)respond_bytes(fd,"200 OK","audio/mp4",body,size,generation);
        else respond(fd,"404 Not Found","{\"ok\":false,\"error\":\"audio_not_available\"}");
        free(body);return;
    }
    if(!strcmp(method,"GET") && (media_init || media_segment || hls_init)) {
        uint8_t *body=NULL;unsigned generation=0;
        size_t size=airtizen_video_copy(media_init || hls_init,media_sequence,&body,&generation);
        if(hls_init && generation!=hls_generation)size=0;
        if(size)respond_bytes(fd,"200 OK","video/mp4",body,size,generation);
        else respond(fd,"410 Gone","{\"ok\":false,\"error\":\"media_not_available\"}");
        free(body);return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/status")) {
        respond(fd, "200 OK", status_lite ? airtizen_runtime_status_lite_json() : airtizen_runtime_status_json()); return;
    }
    if (lights && (!strcmp(method, "POST") ? path[7] == '/' : !strcmp(method, "GET") && !path[7])) {
        char state[160];
        if (path[7]) {
            if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
            if (airtizen_govee_set(path + 8)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_lights\"}"); return; }
        }
        airtizen_govee_json(state, sizeof(state)); respond(fd, "200 OK", state); return;
    }
    if (wled && (!strcmp(method, "POST") ? path[5] == '/' : !strcmp(method, "GET") && !path[5])) {
        char state[200];
        if (path[5]) {
            if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
            if (airtizen_wled_set(path + 6)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_lights\"}"); return; }
        }
        airtizen_wled_json(state, sizeof(state)); respond(fd, "200 OK", state); return;
    }
    if (snapcast && (!strcmp(method, "POST") ? path[9] == '/' : !strcmp(method, "GET") && !path[9])) {
        char state[320];
        if (path[9]) {
            if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
            if (airtizen_snapcast_set(path + 10)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_snapcast\"}"); return; }
        }
        airtizen_snapcast_json(state, sizeof(state)); respond(fd, "200 OK", state); return;
    }
    if (!strcmp(method, "POST") && remote_command) {
        /* TV remote: drive the sender's playback (DACP). */
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        if (airtizen_dacp_command(path + 8)) { respond(fd, "409 Conflict", "{\"ok\":false,\"error\":\"remote_unavailable\"}"); return; }
        respond(fd, "200 OK", "{\"ok\":true}"); return;
    }
    if (!strcmp(method, "POST") && rename) {
        char name[64]; size_t in = 6, out = 0; int bad = 0;
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        /* Percent-encoded name: printable ASCII only, validated by the runtime. */
        while (path[in] && out + 1 < sizeof(name)) {
            if (path[in] == '%') {
                unsigned value;
                if (!isxdigit((unsigned char)path[in + 1]) || !isxdigit((unsigned char)path[in + 2]) || sscanf(path + in + 1, "%2x", &value) != 1) { bad = 1; break; }
                name[out++] = (char)value; in += 3;
            } else name[out++] = path[in++];
        }
        name[out] = 0;
        if (bad || path[in] || airtizen_runtime_rename(name)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_name\"}"); return; }
        respond(fd, "200 OK", airtizen_runtime_status_json()); return;
    }
    if (!strcmp(method, "POST") && test_signal) {
        /* /test/<off|pink|sine|sweep>/<Hz>/<channels> */
        char name[8]; int hz, channels, used = 0, signal = -1; char out[128];
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        if (sscanf(path + 6, "%7[a-z]/%d/%d%n", name, &hz, &channels, &used) == 3 && !path[6 + used])
            signal = !strcmp(name, "off") ? AIRTIZEN_TEST_OFF : !strcmp(name, "pink") ? AIRTIZEN_TEST_PINK : !strcmp(name, "sine") ? AIRTIZEN_TEST_SINE : !strcmp(name, "sweep") ? AIRTIZEN_TEST_SWEEP : -1;
        if (signal < 0 || airtizen_test_signal(signal, hz, channels)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_test_signal\"}"); return; }
        airtizen_test_signal_json(out, sizeof(out)); respond(fd, "200 OK", out); return;
    }
    if (!strcmp(method, "POST") && transition) {
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        airtizen_core_set_transition(path[12] == 'f' ? AIRTIZEN_TRANSITION_FADE : path[12] == 'g' ? AIRTIZEN_TRANSITION_GAPLESS : AIRTIZEN_TRANSITION_OFF); respond(fd, "200 OK", airtizen_runtime_status_json()); return;
    }
    if (!strcmp(method, "POST") && dlna) {
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        int failed = airtizen_runtime_set_dlna(path[6] == '1'); /* before the status is read */
        respond(fd, failed ? "503 Service Unavailable" : "200 OK", airtizen_runtime_status_json()); return;
    }
    if (!strcmp(method, "POST") && logging) {
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        airtizen_runtime_set_logging(path[9] == '1');
        respond(fd, "200 OK", "{\"ok\":true}"); return;
    }
    if (!strcmp(method, "POST") && output) {
        /* Music as PCM, or as an AC-3/DTS bitstream for a decoder on the TV's output. */
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        /* /output/<format>[/<rear delay us>/<crossover Hz>[/<front us>/<sub us>/<polarity flags>
         * [/<front level>/<rear level>/<sub level>, tenths of a dB/<crossover slope>]]] */
        char format[16]; int delay, crossover, front, sub, flags, level[3], slope, used = 0, bad;
        const char *arg = path + 8;
        if (sscanf(arg, "%15[a-z0-9.-]/%d/%d/%d/%d/%d/%d/%d/%d/%d%n", format, &delay, &crossover, &front, &sub, &flags, &level[0], &level[1], &level[2], &slope, &used) == 10 && !arg[used])
            bad = airtizen_bitstream_set_slope(slope) || airtizen_bitstream_levels(level[0], level[1], level[2]) || airtizen_bitstream_align(front, sub, flags) || airtizen_bitstream_tune(delay, crossover) || airtizen_bitstream_set(format);
        else if ((used = 0, sscanf(arg, "%15[a-z0-9.-]/%d/%d/%d/%d/%d%n", format, &delay, &crossover, &front, &sub, &flags, &used) == 6) && !arg[used])
            bad = airtizen_bitstream_align(front, sub, flags) || airtizen_bitstream_tune(delay, crossover) || airtizen_bitstream_set(format);
        else if ((used = 0, sscanf(arg, "%15[a-z0-9.-]/%d/%d%n", format, &delay, &crossover, &used) == 3) && !arg[used])
            bad = airtizen_bitstream_tune(delay, crossover) || airtizen_bitstream_set(format);
        else bad = airtizen_bitstream_set(arg);
        if (bad) {
            respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_output\"}"); return;
        }
        respond(fd, "200 OK", "{\"ok\":true}"); return;
    }
    if (!strcmp(method, "POST") && eq_settings) {
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        if (airtizen_eq_set_csv(path + 4)) { respond(fd, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_eq\"}"); return; }
        respond(fd, "200 OK", airtizen_eq_active() ? "{\"ok\":true,\"eq\":\"active\"}" : "{\"ok\":true,\"eq\":\"bypass\"}"); return;
    }
    if (!strcmp(method, "POST") && discovery_profile) {
        int rc;
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        rc = airtizen_runtime_set_discovery_profile(path + 11);
        respond(fd, rc == 0 ? "200 OK" : "503 Service Unavailable", airtizen_runtime_status_json()); return;
    }
    if (!strcmp(method, "POST") && (!strcmp(path, "/start") || !strcmp(path, "/stop"))) {
        int rc = 0;
        /* Embedded mode requires the per-app token; development mode retains
         * the custom-header check against simple cross-origin forms. */
        if (!control) { respond(fd, "403 Forbidden", "{\"ok\":false,\"error\":\"control_header_required\"}"); return; }
        if (!strcmp(path, "/start")) rc = airtizen_runtime_start(NULL);
        else airtizen_runtime_stop();
        respond(fd, rc == 0 ? "200 OK" : "503 Service Unavailable", airtizen_runtime_status_json()); return;
    }
    respond(fd, "405 Method Not Allowed", "{\"ok\":false,\"error\":\"method_not_allowed\"}");
}
static void *server_thread(void *arg) {
    (void)arg;
    for (;;) {
        fd_set fds;
        int maximum = g_server_fd > g_stop[0] ? g_server_fd : g_stop[0];
        int rc;
        FD_ZERO(&fds); FD_SET(g_server_fd, &fds); FD_SET(g_stop[0], &fds);
        if (g_lan_fd >= 0) { FD_SET(g_lan_fd, &fds); if (g_lan_fd > maximum) maximum = g_lan_fd; }
        rc = select(maximum + 1, &fds, NULL, NULL, NULL);
        if (rc < 0) { if (errno == EINTR) continue; break; }
        if (FD_ISSET(g_stop[0], &fds)) break;
        if (FD_ISSET(g_server_fd, &fds)) {
            int fd = accept(g_server_fd, NULL, NULL);
            if (fd < 0) continue;
            handle_client(fd, 0); close(fd);
        }
        if (g_lan_fd >= 0 && FD_ISSET(g_lan_fd, &fds)) {
            int fd = accept(g_lan_fd, NULL, NULL);
            if (fd >= 0) { handle_client(fd, 1); close(fd); }
        }
    }
    return NULL;
}
int airtizen_control_http_start(unsigned short port) {
    struct sockaddr_in addr;
    int on = 1;
    if (g_started) return 0;
    g_server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_server_fd < 0) return -1;
    setsockopt(g_server_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET; addr.sin_port = htons(port); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_server_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(g_server_fd, 8) != 0 || pipe(g_stop) != 0) goto failed;
    g_port = port;
    /* The phone remote's interface, two ports up on loopback only: the LAN
     * reaches it through the HTTPS front one port up (airtizen_tls). The
     * receiver works without it. */
    if ((g_lan_fd = socket(AF_INET, SOCK_STREAM, 0)) >= 0) {
        setsockopt(g_lan_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        addr.sin_port = htons((unsigned short)(port + 2)); addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(g_lan_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(g_lan_fd, 8) != 0) { close(g_lan_fd); g_lan_fd = -1; }
    }
    if (pthread_create(&g_thread, NULL, server_thread, NULL) != 0) goto failed;
    g_started = 1; return 0;
failed:
    close(g_server_fd); g_server_fd = -1;
    if (g_lan_fd >= 0) { close(g_lan_fd); g_lan_fd = -1; }
    if (g_stop[0] >= 0) close(g_stop[0]);
    if (g_stop[1] >= 0) close(g_stop[1]);
    g_stop[0] = g_stop[1] = -1;
    return -2;
}
void airtizen_control_http_stop(void) {
    char stop = 1;
    if (!g_started) return;
    (void)write(g_stop[1], &stop, 1); pthread_join(g_thread, NULL);
    close(g_server_fd); close(g_stop[0]); close(g_stop[1]);
    if (g_lan_fd >= 0) close(g_lan_fd);
    airtizen_tls_stop();
    g_server_fd = g_lan_fd = g_stop[0] = g_stop[1] = -1; g_started = 0;
}
