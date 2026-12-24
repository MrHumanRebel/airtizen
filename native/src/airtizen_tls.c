#include "airtizen_tls.h"
#include "airtizen_mdns.h"
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/oid.h>
#include <mbedtls/pem.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_cache.h>
#include <mbedtls/x509_crt.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* NaCl: no SIGPIPE */
#endif
#define CA_NAME "CN=AirTizen local CA,O=AirTizen"
#define CA_YEARS 20
#define CERT_YEARS 2 /* iOS takes at most 825 days */
#define RENEW_S (700 * 86400L)
#define CONNECTIONS 24 /* a few phones, each with its browser's parallel connections */
#define HEAD_MAX 16384
#define BODY_MAX 65536
#define IDLE_S 10

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_rng_ready, g_running, g_listen = -1, g_stop[2] = { -1, -1 }, g_connections;
static unsigned short g_backend;
static pthread_t g_thread;
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_ssl_cache_context g_cache;
static mbedtls_pk_context g_ca_key;
static mbedtls_x509_crt g_ca;
static int g_have_ca;

/* What one connection uses; replaced when the address changes, freed by the last user. */
typedef struct { mbedtls_ssl_config conf; mbedtls_x509_crt chain; mbedtls_pk_context key; struct in_addr address; time_t made; int users; } server;
static server *g_server;
/* Near its end, or made before the TV's clock was set. */
static int stale(const server *s) { long age = (long)(time(NULL) - s->made); return age > RENEW_S || age < -86400; }

/* Session cache ageing only: seconds are enough. */
mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)time(NULL) * 1000; }

static int urandom(void *unused, unsigned char *out, size_t length, size_t *got) {
    FILE *f = fopen("/dev/urandom", "rb"); size_t n;
    (void)unused;
    if (!f) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    n = fread(out, 1, length, f); fclose(f);
    *got = n;
    return n == length ? 0 : MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
}
static int rng_locked(void) {
    if (g_rng_ready) return 0;
    mbedtls_entropy_init(&g_entropy); mbedtls_ctr_drbg_init(&g_drbg);
    if (mbedtls_entropy_add_source(&g_entropy, urandom, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG) ||
        mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, (const unsigned char *)"airtizen-tls", 12)) {
        mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_entropy); return -1;
    }
    mbedtls_ssl_cache_init(&g_cache);
    g_rng_ready = 1;
    return 0;
}
static int new_key(mbedtls_pk_context *key) {
    mbedtls_pk_init(key);
    return mbedtls_pk_setup(key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) ||
           mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(*key), mbedtls_ctr_drbg_random, &g_drbg) ? -1 : 0;
}
static void stamp(char out[15], time_t at) { struct tm t; gmtime_r(&at, &t); strftime(out, 15, "%Y%m%d%H%M%S", &t); }
/* Years added to the date, not seconds to a time_t: the TV's has 32 bits and wraps in 2038, which made the CA expired from birth. */
static void stamp_after(char out[15], time_t at, int years) {
    struct tm t; gmtime_r(&at, &t); t.tm_year += years; if (t.tm_mday > 28) t.tm_mday = 28; /* no 29 February there */
    strftime(out, 15, "%Y%m%d%H%M%S", &t);
}
/* In or past its last year, or wrapped by 3.0.0 and before (1910). */
static int ends_soon(const mbedtls_x509_crt *crt) { time_t now = time(NULL); struct tm t; gmtime_r(&now, &t); return crt->valid_to.year <= t.tm_year + 1900; }
/* A certificate as PEM: the CA (signed by itself) or the TV's, for one IPv4 address. */
static int write_cert(mbedtls_pk_context *subject, const char *name, const struct in_addr *address, time_t now, int years, unsigned char *out, size_t size) {
    mbedtls_x509write_cert crt; unsigned char serial[16]; char a[15], b[15]; int rc;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, subject);
    mbedtls_x509write_crt_set_issuer_key(&crt, &g_ca_key);
    stamp(a, now - 86400); stamp_after(b, now, years);
    rc = mbedtls_ctr_drbg_random(&g_drbg, serial, sizeof(serial));
    serial[0] &= 0x7f; serial[0] |= 0x01; /* positive, 16 bytes */
    if (!rc) rc = mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial));
    if (!rc) rc = mbedtls_x509write_crt_set_subject_name(&crt, name);
    if (!rc) rc = mbedtls_x509write_crt_set_issuer_name(&crt, CA_NAME);
    if (!rc) rc = mbedtls_x509write_crt_set_validity(&crt, a, b);
    if (!address) {
        if (!rc) rc = mbedtls_x509write_crt_set_basic_constraints(&crt, 1, 0);
        if (!rc) rc = mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_KEY_CERT_SIGN | MBEDTLS_X509_KU_CRL_SIGN);
    } else {
        /* What iOS asks of a server certificate: SAN, serverAuth, at most 825 days. */
        static const char server_auth[] = MBEDTLS_OID_SERVER_AUTH;
        mbedtls_asn1_sequence usage; mbedtls_x509_san_list san;
        memset(&usage, 0, sizeof(usage)); usage.buf.tag = MBEDTLS_ASN1_OID; usage.buf.p = (unsigned char *)server_auth; usage.buf.len = MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH);
        memset(&san, 0, sizeof(san)); san.node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
        san.node.san.unstructured_name.p = (unsigned char *)&address->s_addr; san.node.san.unstructured_name.len = 4;
        if (!rc) rc = mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1);
        if (!rc) rc = mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
        if (!rc) rc = mbedtls_x509write_crt_set_ext_key_usage(&crt, &usage);
        if (!rc) rc = mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san);
    }
    if (!rc) rc = mbedtls_x509write_crt_pem(&crt, out, size, mbedtls_ctr_drbg_random, &g_drbg);
    mbedtls_x509write_crt_free(&crt);
    return rc ? -1 : 0;
}

char *airtizen_tls_identity(const char *bundle, size_t size) {
    static unsigned char key_pem[1024], cert_pem[2048];
    char *copy = NULL, *out = NULL; int ok = 0;
    pthread_mutex_lock(&g_lock);
    if (rng_locked()) goto done;
    if (g_have_ca) { mbedtls_pk_free(&g_ca_key); mbedtls_x509_crt_free(&g_ca); g_have_ca = 0; }
    mbedtls_pk_init(&g_ca_key); mbedtls_x509_crt_init(&g_ca);
    if (bundle && size && size < 8192 && (copy = malloc(size + 1))) {
        memcpy(copy, bundle, size); copy[size] = 0;
        ok = !mbedtls_pk_parse_key(&g_ca_key, (unsigned char *)copy, size + 1, NULL, 0, mbedtls_ctr_drbg_random, &g_drbg) &&
             mbedtls_pk_get_type(&g_ca_key) == MBEDTLS_PK_ECKEY &&
             !mbedtls_x509_crt_parse(&g_ca, (unsigned char *)copy, size + 1) && g_ca.MBEDTLS_PRIVATE(ca_istrue) &&
             !ends_soon(&g_ca) &&
             !mbedtls_pk_check_pair(&g_ca.pk, &g_ca_key, mbedtls_ctr_drbg_random, &g_drbg);
        memset(copy, 0, size); free(copy);
    }
    if (!ok) {
        time_t now = time(NULL);
        mbedtls_pk_free(&g_ca_key); mbedtls_x509_crt_free(&g_ca); mbedtls_x509_crt_init(&g_ca);
        if (new_key(&g_ca_key) || write_cert(&g_ca_key, CA_NAME, NULL, now, CA_YEARS, cert_pem, sizeof(cert_pem)) ||
            mbedtls_x509_crt_parse(&g_ca, cert_pem, strlen((char *)cert_pem) + 1)) { mbedtls_pk_free(&g_ca_key); mbedtls_x509_crt_free(&g_ca); goto done; }
    }
    if (mbedtls_pk_write_key_pem(&g_ca_key, key_pem, sizeof(key_pem)) ||
        mbedtls_pem_write_buffer("-----BEGIN CERTIFICATE-----\n", "-----END CERTIFICATE-----\n", g_ca.raw.p, g_ca.raw.len, cert_pem, sizeof(cert_pem), &size)) goto done;
    if ((out = malloc(strlen((char *)key_pem) + strlen((char *)cert_pem) + 1))) { strcpy(out, (char *)key_pem); strcat(out, (char *)cert_pem); }
    g_have_ca = out != NULL;
done:
    memset(key_pem, 0, sizeof(key_pem));
    pthread_mutex_unlock(&g_lock);
    return out;
}

static void release(server *s) {
    int last;
    pthread_mutex_lock(&g_lock); last = --s->users == 0 && s != g_server; pthread_mutex_unlock(&g_lock);
    if (last) { mbedtls_ssl_config_free(&s->conf); mbedtls_x509_crt_free(&s->chain); mbedtls_pk_free(&s->key); free(s); }
}
/* A server certificate for the TV's address now; called with g_lock held. */
static int refresh_locked(void) {
    static unsigned char pem[2048]; struct in_addr address; server *s, *old = g_server; time_t now = time(NULL);
    if (airtizen_mdns_address(&address)) address.s_addr = htonl(INADDR_LOOPBACK);
    if (old && old->address.s_addr == address.s_addr && !stale(old)) return 0;
    if (!(s = calloc(1, sizeof(*s)))) return -1;
    mbedtls_ssl_config_init(&s->conf); mbedtls_x509_crt_init(&s->chain);
    {
        char name[64], ip[16]; inet_ntop(AF_INET, &address, ip, sizeof(ip)); snprintf(name, sizeof(name), "CN=%s,O=AirTizen", ip);
        if (new_key(&s->key) || write_cert(&s->key, name, &address, now, CERT_YEARS, pem, sizeof(pem)) ||
            mbedtls_x509_crt_parse(&s->chain, pem, strlen((char *)pem) + 1) || mbedtls_x509_crt_parse_der(&s->chain, g_ca.raw.p, g_ca.raw.len) ||
            mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) ||
            mbedtls_ssl_conf_own_cert(&s->conf, &s->chain, &s->key)) {
            mbedtls_ssl_config_free(&s->conf); mbedtls_x509_crt_free(&s->chain); mbedtls_pk_free(&s->key); free(s); return -1;
        }
    }
    mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &g_drbg);
    mbedtls_ssl_conf_session_cache(&s->conf, &g_cache, mbedtls_ssl_cache_get, mbedtls_ssl_cache_set);
    s->address = address; s->made = now; s->users = 1; g_server = s;
    if (old && --old->users == 0) { mbedtls_ssl_config_free(&old->conf); mbedtls_x509_crt_free(&old->chain); mbedtls_pk_free(&old->key); free(old); }
    return 0;
}

/* ---------- one connection ---------- */
typedef struct { int fd; int first; } peer;
static int wait_readable(int fd, int seconds) { fd_set r; struct timeval t = { seconds, 0 }; FD_ZERO(&r); FD_SET(fd, &r); return select(fd + 1, &r, NULL, NULL, &t) == 1 ? 0 : -1; }
static int net_recv(void *ctx, unsigned char *buf, size_t len) {
    peer *l = ctx; ssize_t n;
    if (!len) return 0;
    if (l->first >= 0) { buf[0] = (unsigned char)l->first; l->first = -1; return 1; }
    if (wait_readable(l->fd, IDLE_S)) return MBEDTLS_ERR_SSL_TIMEOUT;
    n = recv(l->fd, buf, len, 0);
    return n > 0 ? (int)n : n == 0 ? MBEDTLS_ERR_SSL_CONN_EOF : MBEDTLS_ERR_NET_RECV_FAILED;
}
static int net_send(void *ctx, const unsigned char *buf, size_t len) {
    ssize_t n = send(((peer *)ctx)->fd, buf, len, MSG_NOSIGNAL);
    return n >= 0 ? (int)n : MBEDTLS_ERR_NET_SEND_FAILED;
}
static int send_all(int fd, const void *data, size_t size) {
    size_t done = 0;
    while (done < size) { ssize_t n = send(fd, (const char *)data + done, size - done, MSG_NOSIGNAL); if (n <= 0) return -1; done += (size_t)n; }
    return 0;
}
static size_t content_length(const char *head) {
    const char *p = head;
    while ((p = strchr(p, '\n'))) { ++p; if (!strncasecmp(p, "Content-Length:", 15)) return (size_t)strtoul(p + 15, NULL, 10); }
    return 0;
}
/* Plain HTTP on the HTTPS port: the CA to install, or on to https://. */
static void plain(int fd, int first) {
    char head[2048], path[256] = "/", host[128] = "", reply[640]; size_t have = 1; ssize_t n; const char *h;
    head[0] = (char)first; head[1] = 0;
    while (have < sizeof(head) - 1 && !strstr(head, "\r\n\r\n")) {
        if (wait_readable(fd, 5) || (n = recv(fd, head + have, sizeof(head) - 1 - have, 0)) <= 0) return;
        have += (size_t)n; head[have] = 0;
    }
    head[have] = 0;
    sscanf(head, "%*s %255s", path);
    for (h = head; (h = strchr(h, '\n')); ) if (!strncasecmp(++h, "Host:", 5)) { sscanf(h + 5, " %127[^\r\n]", host); break; }
    if (!strcmp(path, "/ca.crt") || !strcmp(path, "/ca")) {
        unsigned char der[1024]; size_t size = 0;
        pthread_mutex_lock(&g_lock); if (g_have_ca && g_ca.raw.len <= sizeof(der)) { memcpy(der, g_ca.raw.p, g_ca.raw.len); size = g_ca.raw.len; } pthread_mutex_unlock(&g_lock);
        snprintf(reply, sizeof(reply), "HTTP/1.1 200 OK\r\nContent-Type: application/x-x509-ca-cert\r\nContent-Disposition: attachment; filename=\"AirTizen-CA.crt\"\r\n"
            "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n", size);
        if (!send_all(fd, reply, strlen(reply))) send_all(fd, der, size);
        return;
    }
    {   /* The host and path come from the request: only safe characters go into the header. */
        const char *c;
        for (c = host; *c; ++c) if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == ':' || *c == '-')) { host[0] = 0; break; }
        for (c = path; *c; ++c) if (*c <= ' ' || *c > '~') { snprintf(path, sizeof(path), "/phone"); break; }
        if (!host[0]) { send_all(fd, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", 66); return; }
    }
    snprintf(reply, sizeof(reply), "HTTP/1.1 301 Moved Permanently\r\nLocation: https://%s%s\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", host, path);
    send_all(fd, reply, strlen(reply));
}
static int backend(void) {
    struct sockaddr_in a; int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(g_backend); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a))) { close(fd); return -1; }
    return fd;
}
static int ssl_write_all(mbedtls_ssl_context *ssl, const unsigned char *data, size_t size) {
    while (size) { int n = mbedtls_ssl_write(ssl, data, size); if (n <= 0) return -1; data += n; size -= (size_t)n; }
    return 0;
}
/* Requests over one TLS connection, each on to the plain interface; its
 * "Connection: close" becomes keep-alive, so the phone reuses the session. */
static void secure(int fd, int first) {
    mbedtls_ssl_context ssl; peer l = { fd, first }; server *s; char *buffer = malloc(HEAD_MAX + BODY_MAX + 1); int rc;
    pthread_mutex_lock(&g_lock); if (g_server && stale(g_server)) refresh_locked(); s = g_server; if (s) ++s->users; pthread_mutex_unlock(&g_lock);
    if (!s || !buffer) { free(buffer); if (s) release(s); return; }
    mbedtls_ssl_init(&ssl);
    if (mbedtls_ssl_setup(&ssl, &s->conf)) goto done;
    mbedtls_ssl_set_bio(&ssl, &l, net_send, net_recv, NULL);
    while ((rc = mbedtls_ssl_handshake(&ssl)) != 0) if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) goto done;
    for (;;) {
        size_t have = 0, need, head_end; char *end; int out; unsigned char chunk[16384]; ssize_t n; char *close_header;
        /* the request head */
        for (;;) {
            buffer[have] = 0;
            if ((end = strstr(buffer, "\r\n\r\n"))) break;
            if (have >= HEAD_MAX) goto done;
            rc = mbedtls_ssl_read(&ssl, (unsigned char *)buffer + have, HEAD_MAX - have);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ) continue;
            if (rc <= 0) goto done;
            have += (size_t)rc;
        }
        head_end = (size_t)(end + 4 - buffer);
        if ((need = content_length(buffer)) > BODY_MAX) goto done;
        while (have < head_end + need) {
            rc = mbedtls_ssl_read(&ssl, (unsigned char *)buffer + have, head_end + need - have);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ) continue;
            if (rc <= 0) goto done;
            have += (size_t)rc;
        }
        if ((out = backend()) < 0 || send_all(out, buffer, head_end + need)) { if (out >= 0) close(out); goto done; }
        /* the whole response: the interface always closes after it */
        have = 0;
        while (wait_readable(out, 15) == 0 && (n = recv(out, chunk, sizeof(chunk), 0)) > 0) {
            if (have + (size_t)n > HEAD_MAX + BODY_MAX) {
                /* larger than the buffer (the page itself): stream the rest as it comes */
                if (ssl_write_all(&ssl, (unsigned char *)buffer, have) || ssl_write_all(&ssl, chunk, (size_t)n)) { close(out); goto done; }
                while (wait_readable(out, 15) == 0 && (n = recv(out, chunk, sizeof(chunk), 0)) > 0) if (ssl_write_all(&ssl, chunk, (size_t)n)) { close(out); goto done; }
                close(out); goto done; /* sent with "Connection: close": the phone opens a new one */
            }
            memcpy(buffer + have, chunk, (size_t)n); have += (size_t)n;
        }
        close(out);
        if (!have) goto done;
        buffer[have] = 0;
        if ((end = strstr(buffer, "\r\n\r\n")) && (close_header = strstr(buffer, "\r\nConnection: close\r\n")) && close_header < end && have + 6 <= HEAD_MAX + BODY_MAX) {
            char *word = close_header + 14; /* "close" -> "keep-alive" */
            memmove(word + 10, word + 5, have - (size_t)(word + 5 - buffer));
            memcpy(word, "keep-alive", 10); have += 5;
        }
        if (ssl_write_all(&ssl, (unsigned char *)buffer, have)) goto done;
    }
done:
    mbedtls_ssl_close_notify(&ssl);
    mbedtls_ssl_free(&ssl); free(buffer); release(s);
}
static void *connection(void *arg) {
    int fd = (int)(intptr_t)arg; unsigned char b;
    if (!wait_readable(fd, 10) && recv(fd, &b, 1, 0) == 1) { if (b == 0x16) secure(fd, b); else plain(fd, b); }
    close(fd);
    pthread_mutex_lock(&g_lock); --g_connections; pthread_mutex_unlock(&g_lock);
    return NULL;
}
static void *listener(void *unused) {
    pthread_attr_t attr;
    (void)unused;
    pthread_attr_init(&attr); pthread_attr_setstacksize(&attr, 256 * 1024);
    for (;;) {
        fd_set r; int fd, max = g_listen > g_stop[0] ? g_listen : g_stop[0], busy; pthread_t t;
        FD_ZERO(&r); FD_SET(g_listen, &r); FD_SET(g_stop[0], &r);
        if (select(max + 1, &r, NULL, NULL, NULL) < 0) { if (errno == EINTR) continue; break; }
        if (FD_ISSET(g_stop[0], &r)) break;
        if ((fd = accept(g_listen, NULL, NULL)) < 0) continue;
        pthread_mutex_lock(&g_lock); busy = g_connections >= CONNECTIONS; if (!busy) ++g_connections; pthread_mutex_unlock(&g_lock);
        if (busy || pthread_create(&t, &attr, connection, (void *)(intptr_t)fd)) {
            close(fd);
            if (!busy) { pthread_mutex_lock(&g_lock); --g_connections; pthread_mutex_unlock(&g_lock); }
            continue;
        }
        pthread_detach(t);
    }
    pthread_attr_destroy(&attr);
    return NULL;
}
int airtizen_tls_start(unsigned short port, unsigned short back) {
    struct sockaddr_in a; int on = 1, rc;
    pthread_mutex_lock(&g_lock);
    if (!g_have_ca) { pthread_mutex_unlock(&g_lock); return -1; }
    rc = refresh_locked();
    if (rc || g_running) { pthread_mutex_unlock(&g_lock); return rc; }
    g_backend = back;
    if ((g_listen = socket(AF_INET, SOCK_STREAM, 0)) < 0) goto failed;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_listen, (struct sockaddr *)&a, sizeof(a)) || listen(g_listen, 8) || pipe(g_stop)) goto failed;
    if (pthread_create(&g_thread, NULL, listener, NULL)) goto failed;
    g_running = 1;
    pthread_mutex_unlock(&g_lock);
    return 0;
failed:
    if (g_listen >= 0) close(g_listen);
    if (g_stop[0] >= 0) { close(g_stop[0]); close(g_stop[1]); }
    g_listen = g_stop[0] = g_stop[1] = -1;
    pthread_mutex_unlock(&g_lock);
    return -1;
}
void airtizen_tls_stop(void) {
    char b = 1; int running;
    pthread_mutex_lock(&g_lock); running = g_running; g_running = 0; pthread_mutex_unlock(&g_lock);
    if (!running) return;
    (void)write(g_stop[1], &b, 1); pthread_join(g_thread, NULL);
    close(g_listen); close(g_stop[0]); close(g_stop[1]); g_listen = g_stop[0] = g_stop[1] = -1;
}
int airtizen_tls_running(void) { int r; pthread_mutex_lock(&g_lock); r = g_running; pthread_mutex_unlock(&g_lock); return r; }
