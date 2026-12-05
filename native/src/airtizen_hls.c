#include "airtizen_hls.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t size, capacity; int failed; } buffer;
typedef struct { char *url; char *data; size_t size; } media;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_generation, g_request_id;
static int g_active, g_ready, g_want, g_sent; /* g_want: -1 master, >=0 media, -2 none */
static char g_session[65], g_master_url[2049], g_prefix[2049];
static char *g_master; /* filtered master (or the media playlist itself) */
static media g_media[AIRTIZEN_HLS_MAX_MEDIA];
static unsigned g_media_count;
static double g_start;

static void put(buffer *b, const char *text, size_t size) {
    char *grown;
    if (b->failed) return;
    if (b->size + size + 1 > b->capacity) {
        size_t capacity = b->capacity ? b->capacity : 4096;
        while (capacity < b->size + size + 1) capacity *= 2;
        if (capacity > 3 * AIRTIZEN_HLS_MAX_PLAYLIST) { b->failed = 1; return; }
        grown = realloc(b->data, capacity);
        if (!grown) { b->failed = 1; return; }
        b->data = grown; b->capacity = capacity;
    }
    memcpy(b->data + b->size, text, size); b->size += size; b->data[b->size] = 0;
}
static void puts_(buffer *b, const char *text) { put(b, text, strlen(text)); }
static char *finish(buffer *b) { if (b->failed) { free(b->data); return NULL; } if (!b->data) { b->data = malloc(1); if (b->data) b->data[0] = 0; } return b->data; }

/* Attribute value of a tag line (quoted or bare); copied into out. */
static int attribute(const char *line, const char *name, char *out, size_t size) {
    size_t n = strlen(name);
    const char *p = strchr(line, ':');
    while (p && *p) {
        const char *end;
        ++p;
        while (*p == ' ') ++p;
        if (!strncmp(p, name, n) && p[n] == '=') {
            p += n + 1;
            if (*p == '"') { ++p; end = strchr(p, '"'); }
            else { end = p; while (*end && *end != ',' && *end != '\r' && *end != '\n') ++end; }
            if (!end || (size_t)(end - p) >= size) return 0;
            memcpy(out, p, (size_t)(end - p)); out[end - p] = 0; return 1;
        }
        /* skip to next attribute, honouring quotes */
        while (*p && *p != ',' && *p != '\n') { if (*p == '"') { p = strchr(p + 1, '"'); if (!p) return 0; } ++p; }
        if (*p != ',') return 0;
    }
    return 0;
}
/* Copy of a tag line without the named attributes. */
static void strip_attributes(buffer *b, const char *line, size_t length, const char **names) {
    const char *colon = memchr(line, ':', length), *p, *end = line + length;
    int first = 1;
    if (!colon) { put(b, line, length); return; }
    put(b, line, (size_t)(colon - line + 1));
    p = colon + 1;
    while (p < end) {
        const char *q = p; unsigned i; int skip = 0;
        while (q < end && *q != ',') { if (*q == '"') { q = memchr(q + 1, '"', (size_t)(end - q - 1)); if (!q) q = end; else ++q; continue; } ++q; }
        for (i = 0; names[i]; ++i) { size_t n = strlen(names[i]); if ((size_t)(q - p) > n && !strncmp(p, names[i], n) && p[n] == '=') skip = 1; }
        if (!skip) { if (!first) put(b, ",", 1); put(b, p, (size_t)(q - p)); first = 0; }
        p = q < end ? q + 1 : end;
    }
}
static int height_of(const char *line) {
    char value[64]; const char *x;
    if (!attribute(line, "RESOLUTION", value, sizeof(value))) return 0;
    x = strchr(value, 'x'); return x ? atoi(x + 1) : 0;
}
static int playable_variant(const char *line) {
    char codecs[256];
    if (height_of(line) > 1080) return 0;
    if (!attribute(line, "CODECS", codecs, sizeof(codecs))) return 1;
    /* Tizen 3.0 hardware decodes H.264; VP9, AV1 and HEVC variants are skipped. */
    return strstr(codecs, "avc1") != NULL || strstr(codecs, "avc3") != NULL;
}
static size_t line_length(const char *p) { const char *e = strchr(p, '\n'); return e ? (size_t)(e - p) : strlen(p); }

char *airtizen_hls_filter_master(const char *master) {
    buffer out = {0};
    char chosen[16][64], group[64], type[32], def[16];
    unsigned groups = 0, i, kept = 0;
    const char *p;
    static const char *drop[] = {"SUBTITLES", "CLOSED-CAPTIONS", NULL};
    if (!master) return NULL;
    /* One audio rendition per group: DEFAULT=YES, else the first. */
    for (p = master; *p; p += line_length(p) + (p[line_length(p)] ? 1 : 0)) {
        char line[4096]; size_t n = line_length(p);
        if (n >= sizeof(line) || strncmp(p, "#EXT-X-MEDIA:", 13)) continue;
        memcpy(line, p, n); line[n] = 0;
        if (!attribute(line, "TYPE", type, sizeof(type)) || strcmp(type, "AUDIO")) continue;
        if (!attribute(line, "GROUP-ID", group, sizeof(group))) continue;
        for (i = 0; i < groups && strcmp(chosen[i], group); ++i) {}
        if (i < groups) continue;
        if (attribute(line, "DEFAULT", def, sizeof(def)) && !strcmp(def, "YES") && groups < 16) { snprintf(chosen[groups++], 64, "%s", group); }
    }
    {
        int seen[16] = {0}; char seen_group[16][64]; unsigned seen_count = 0;
        int skip_uri = 0;
        for (p = master; *p; p += line_length(p) + (p[line_length(p)] ? 1 : 0)) {
            char line[4096]; size_t n = line_length(p), len;
            if (n >= sizeof(line)) { if (!skip_uri) { put(&out, p, n); put(&out, "\n", 1); } skip_uri = 0; continue; }
            memcpy(line, p, n); line[n] = 0;
            len = n; if (len && line[len - 1] == '\r') line[--len] = 0;
            if (!strncmp(line, "#EXT-X-I-FRAME-STREAM-INF", 25)) continue;
            if (!strncmp(line, "#EXT-X-MEDIA:", 13)) {
                if (!attribute(line, "TYPE", type, sizeof(type))) continue;
                if (!strcmp(type, "SUBTITLES") || !strcmp(type, "CLOSED-CAPTIONS")) continue;
                if (!strcmp(type, "AUDIO") && attribute(line, "GROUP-ID", group, sizeof(group))) {
                    int has_default = 0, keep;
                    for (i = 0; i < groups; ++i) if (!strcmp(chosen[i], group)) has_default = 1;
                    for (i = 0; i < seen_count && strcmp(seen_group[i], group); ++i) {}
                    if (has_default) keep = attribute(line, "DEFAULT", def, sizeof(def)) && !strcmp(def, "YES") && (i == seen_count || !seen[i]);
                    else keep = i == seen_count;
                    if (!keep) continue;
                    if (i == seen_count && seen_count < 16) { snprintf(seen_group[seen_count], 64, "%s", group); seen[seen_count++] = 1; }
                    else if (i < seen_count) seen[i] = 1;
                }
                put(&out, line, len); put(&out, "\n", 1); continue;
            }
            if (!strncmp(line, "#EXT-X-STREAM-INF:", 18)) {
                if (!playable_variant(line)) { skip_uri = 1; continue; }
                strip_attributes(&out, line, len, drop); put(&out, "\n", 1); skip_uri = 0; ++kept; continue;
            }
            if (line[0] != '#' && len) {
                if (skip_uri) { skip_uri = 0; continue; }
            }
            put(&out, line, len); put(&out, "\n", 1);
        }
    }
    if (!kept) { free(out.data); return strdup(master); } /* let the player try the original */
    return finish(&out);
}

char *airtizen_hls_expand_condensed(const char *media) {
    buffer out = {0};
    const char *tag, *first, *p;
    char base[2048], params[512], prefix[64];
    const char *names[16]; size_t name_len[16]; unsigned count = 0;
    if (!media) return NULL;
    tag = strstr(media, "#YT-EXT-CONDENSED-URL");
    first = strstr(media, "#EXTINF");
    if (!tag || (first && tag > first)) return strdup(media);
    {
        char line[4096]; size_t n = line_length(tag);
        if (n >= sizeof(line)) return NULL;
        memcpy(line, tag, n); line[n] = 0;
        if (!attribute(line, "BASE-URI", base, sizeof(base)) || !attribute(line, "PARAMS", params, sizeof(params)) ||
            !attribute(line, "PREFIX", prefix, sizeof(prefix)) || !base[0] || !params[0] || !prefix[0]) return NULL;
    }
    for (p = params; *p && count < 16; ) {
        const char *c = strchr(p, ',');
        names[count] = p; name_len[count] = c ? (size_t)(c - p) : strlen(p); ++count;
        if (!c) break;
        p = c + 1;
    }
    for (p = media; *p; p += line_length(p) + (p[line_length(p)] ? 1 : 0)) {
        size_t n = line_length(p), plen = strlen(prefix);
        if (p[0] != '#' && n >= plen && !strncmp(p, prefix, plen)) {
            const char *v = p + plen, *end = p + n; unsigned i;
            if (end > v && end[-1] == '\r') --end;
            puts_(&out, base); put(&out, "/", 1);
            for (i = 0; i < count; ++i) {
                const char *slash = i + 1 < count ? memchr(v, '/', (size_t)(end - v)) : NULL;
                const char *value_end = slash ? slash : end;
                if (i + 1 < count && !slash) { free(out.data); return NULL; }
                put(&out, names[i], name_len[i]); put(&out, "/", 1); put(&out, v, (size_t)(value_end - v));
                if (i + 1 < count) { put(&out, "/", 1); v = slash + 1; }
            }
            put(&out, "\n", 1);
        } else { put(&out, p, n); put(&out, "\n", 1); }
    }
    return finish(&out);
}

/* ---------- session ---------- */
static void clear_locked(void) {
    unsigned i;
    free(g_master); g_master = NULL;
    for (i = 0; i < g_media_count; ++i) { free(g_media[i].url); free(g_media[i].data); }
    memset(g_media, 0, sizeof(g_media)); g_media_count = 0;
    g_active = g_ready = g_sent = 0; g_want = -2; g_prefix[0] = g_master_url[0] = 0;
}
int airtizen_hls_is_fcup_location(const char *location) {
    return location && strncmp(location, "http://", 7) && strncmp(location, "https://", 8) && strstr(location, "/master.m3u8") != NULL;
}
int airtizen_hls_begin(const char *location, const char *session, double start) {
    const char *cut;
    size_t i;
    if (!airtizen_hls_is_fcup_location(location) || strlen(location) >= sizeof(g_master_url) || !session || strlen(session) >= sizeof(g_session)) return -1;
    for (i = 0; location[i]; ++i) if ((unsigned char)location[i] < 33 || (unsigned char)location[i] > 126) return -1;
    if (!(start >= 0 && start < 604800)) start = 0;
    pthread_mutex_lock(&g_lock);
    clear_locked();
    ++g_generation; g_active = 1; g_start = start;
    snprintf(g_master_url, sizeof(g_master_url), "%s", location);
    snprintf(g_session, sizeof(g_session), "%s", session);
    cut = strstr(location, "/master.m3u8");
    memcpy(g_prefix, location, (size_t)(cut - location)); g_prefix[cut - location] = 0;
    g_want = -1; g_sent = 0;
    pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_hls_take_request(const char *session, char *url, size_t size, unsigned *id) {
    int result = 0;
    pthread_mutex_lock(&g_lock);
    if (g_active && !g_ready && g_want != -2 && !g_sent && (!session || !session[0] || !strcmp(session, g_session))) {
        const char *want = g_want == -1 ? g_master_url : g_media[g_want].url;
        if (strlen(want) < size) { snprintf(url, size, "%s", want); *id = ++g_request_id; g_sent = 1; result = 1; }
    }
    pthread_mutex_unlock(&g_lock);
    return result;
}
/* Resolve a playlist URI from the master against the sender's prefix. */
static char *resolve(const char *uri) {
    size_t n;
    char *full;
    if (strstr(uri, "://")) return strdup(uri);
    n = strlen(g_prefix) + strlen(uri) + 2;
    full = malloc(n);
    if (full) snprintf(full, n, "%s%s%s", g_prefix, uri[0] == '/' ? "" : "/", uri);
    return full;
}
static int add_media(const char *uri) {
    unsigned i; char *full;
    if (!strncmp(uri, "http://", 7) || !strncmp(uri, "https://", 8)) return 0; /* player fetches it itself */
    full = resolve(uri);
    if (!full) return -1;
    for (i = 0; i < g_media_count; ++i) if (!strcmp(g_media[i].url, full)) { free(full); return 0; }
    if (g_media_count == AIRTIZEN_HLS_MAX_MEDIA) { free(full); return -1; }
    g_media[g_media_count++].url = full; return 0;
}
static int collect_media(const char *master) {
    const char *p; int uri_next = 0;
    for (p = master; *p; p += line_length(p) + (p[line_length(p)] ? 1 : 0)) {
        char line[4096], uri[2048]; size_t n = line_length(p);
        if (n >= sizeof(line)) return -1;
        memcpy(line, p, n); line[n] = 0; if (n && line[n - 1] == '\r') line[n - 1] = 0;
        if (!strncmp(line, "#EXT-X-STREAM-INF:", 18)) { uri_next = 1; continue; }
        if (!strncmp(line, "#EXT-X-MEDIA:", 13) && attribute(line, "URI", uri, sizeof(uri))) { if (add_media(uri)) return -1; continue; }
        if (uri_next && line[0] && line[0] != '#') { uri_next = 0; if (add_media(line)) return -1; }
    }
    return 0;
}
int airtizen_hls_response(const char *url, const char *data, size_t size) {
    int result = -1;
    char *copy;
    if (!url || !data || size < 8 || size > AIRTIZEN_HLS_MAX_PLAYLIST || memcmp(data, "#EXTM3U", 7) || memchr(data, 0, size)) return -1;
    copy = malloc(size + 1);
    if (!copy) return -1;
    memcpy(copy, data, size); copy[size] = 0;
    pthread_mutex_lock(&g_lock);
    if (g_active && !g_ready && g_sent) {
        if (g_want == -1 && (!strcmp(url, g_master_url) || strstr(url, "/master.m3u8"))) {
            if (strstr(copy, "#EXTINF")) { g_master = copy; copy = NULL; g_ready = 1; result = 1; }
            else {
                g_master = airtizen_hls_filter_master(copy);
                if (g_master && !collect_media(g_master)) {
                    if (g_media_count) { g_want = 0; g_sent = 0; result = 0; }
                    else { g_ready = 1; result = 1; }
                }
            }
        } else if (g_want >= 0) {
            /* Replies arrive in request order; prefer an exact URL match. */
            int index = g_want; unsigned i;
            for (i = 0; i < g_media_count; ++i) if (!strcmp(g_media[i].url, url)) { index = (int)i; break; }
            if (index == g_want) {
                g_media[index].data = copy; g_media[index].size = size; copy = NULL;
                if ((unsigned)++g_want < g_media_count) { g_sent = 0; result = 0; }
                else { g_want = -2; g_ready = 1; result = 1; }
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    free(copy);
    return result;
}
void airtizen_hls_stop(void) { pthread_mutex_lock(&g_lock); clear_locked(); ++g_generation; pthread_mutex_unlock(&g_lock); }
unsigned airtizen_hls_generation(void) { unsigned v; pthread_mutex_lock(&g_lock); v = g_generation; pthread_mutex_unlock(&g_lock); return v; }
double airtizen_hls_start(void) { double v; pthread_mutex_lock(&g_lock); v = g_start; pthread_mutex_unlock(&g_lock); return v; }

static void local_url(buffer *b, unsigned generation, int index, const char *token) {
    char text[96];
    if (index < 0) snprintf(text, sizeof(text), "http://127.0.0.1:45110/hls/%u/master.m3u8", generation);
    else snprintf(text, sizeof(text), "http://127.0.0.1:45110/hls/%u/%d.m3u8", generation, index);
    puts_(b, text);
    if (token && token[0]) { puts_(b, "?token="); puts_(b, token); }
}
static int media_index(const char *uri) {
    char *full = resolve(uri); unsigned i; int found = -1;
    if (!full) return -1;
    for (i = 0; i < g_media_count; ++i) if (!strcmp(g_media[i].url, full)) { found = (int)i; break; }
    free(full); return found;
}
static char *rewrite_master(unsigned generation, const char *token) {
    buffer out = {0}; const char *p; int uri_next = 0;
    for (p = g_master; *p; p += line_length(p) + (p[line_length(p)] ? 1 : 0)) {
        char line[4096], uri[2048]; size_t n = line_length(p); int index;
        if (n >= sizeof(line)) { put(&out, p, n); put(&out, "\n", 1); continue; }
        memcpy(line, p, n); line[n] = 0; if (n && line[n - 1] == '\r') line[--n] = 0;
        if (!strncmp(line, "#EXT-X-STREAM-INF:", 18)) uri_next = 1;
        if (!strncmp(line, "#EXT-X-MEDIA:", 13) && attribute(line, "URI", uri, sizeof(uri)) && (index = media_index(uri)) >= 0) {
            char *at = strstr(line, "URI=\"");
            put(&out, line, (size_t)(at - line + 5)); local_url(&out, generation, index, token);
            puts_(&out, at + 5 + strlen(uri)); put(&out, "\n", 1); continue;
        }
        if (uri_next && line[0] && line[0] != '#') {
            uri_next = 0;
            if ((index = media_index(line)) >= 0) { local_url(&out, generation, index, token); put(&out, "\n", 1); continue; }
        }
        put(&out, line, n); put(&out, "\n", 1);
    }
    return finish(&out);
}
size_t airtizen_hls_copy(unsigned generation, const char *name, const char *token, char **out) {
    char *text = NULL;
    int index = -1;
    *out = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_active && g_ready && generation == g_generation && g_master) {
        if (!strcmp(name, "master.m3u8")) text = strstr(g_master, "#EXTINF") ? airtizen_hls_expand_condensed(g_master) : rewrite_master(generation, token);
        else if (sscanf(name, "%d.m3u8", &index) == 1 && index >= 0 && (unsigned)index < g_media_count && g_media[index].data) {
            char check[32]; snprintf(check, sizeof(check), "%d.m3u8", index);
            if (!strcmp(check, name)) text = airtizen_hls_expand_condensed(g_media[index].data);
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!text) return 0;
    *out = text; return strlen(text);
}
