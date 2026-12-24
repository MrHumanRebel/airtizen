#include "airtizen_phone.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CLICKS 64 /* one EQ sweep across all 32 bands between two TV polls */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_token[33], *g_page, *g_ui, *g_plot, g_clicks[CLICKS][40];
static size_t g_page_size, g_ui_size, g_plot_size;
static int g_click_count;
static time_t g_seen; /* a phone's last look: the TV page reads its controls only while one looks */
/* The sign-in code for a computer (it cannot scan the QR code): 6 digits, new
 * with every token the TV sets (each start and each "New code"). Guessing is
 * bounded: 5 wrong codes lock sign-in for 30 s, and after 20 the code is
 * replaced, so a guess succeeds at most 20 times in a million per code shown. */
static char g_code[7];
static int g_wrong;
static time_t g_locked_until;
#define WRONG_LOCK 5
#define WRONG_RETIRE 20
#define LOCK_S 30
#ifdef AIRTIZEN_PHONE_TEST
time_t airtizen_phone_test_clock; /* tests move time on */
#define NOW() (time(NULL) + airtizen_phone_test_clock)
#else
#define NOW() time(NULL)
#endif

static void new_code(void) {
    FILE *f = fopen("/dev/urandom", "rb"); uint32_t r = 0; int ok = 0;
    /* Uniform: values past the last whole million are drawn again. */
    while (f && (ok = fread(&r, sizeof(r), 1, f) == 1) && r >= 4294000000u) {}
    if (f) fclose(f);
    if (ok) snprintf(g_code, sizeof(g_code), "%06u", (unsigned)(r % 1000000u)); else g_code[0] = 0; /* no randomness: no sign-in */
    g_wrong = 0; g_locked_until = 0; r = 0;
}

int airtizen_phone_set_token(const char *token) {
    size_t i;
    if (!token) return -1;
    if (!strcmp(token, "0")) { pthread_mutex_lock(&g_lock); g_token[0] = 0; g_code[0] = 0; g_click_count = 0; pthread_mutex_unlock(&g_lock); return 0; }
    if (strlen(token) != 32) return -1;
    for (i = 0; i < 32; ++i) if (!((token[i] >= '0' && token[i] <= '9') || (token[i] >= 'a' && token[i] <= 'f'))) return -1;
    pthread_mutex_lock(&g_lock); memcpy(g_token, token, 33); new_code(); pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_phone_login(const char *code, char *token_out, size_t capacity, int *wait_s) {
    unsigned different = 0; size_t i; int rc; time_t now = NOW();
    *wait_s = 0;
    if (!code || strlen(code) != 6 || capacity < 33) return -1;
    for (i = 0; i < 6; ++i) if (code[i] < '0' || code[i] > '9') return -1;
    pthread_mutex_lock(&g_lock);
    if (!g_token[0] || !g_code[0]) rc = -1;
    else if (now < g_locked_until) { rc = -2; *wait_s = (int)(g_locked_until - now); }
    else {
        for (i = 0; i < 6; ++i) different |= (unsigned char)code[i] ^ (unsigned char)g_code[i];
        if (!different) { memcpy(token_out, g_token, 33); g_wrong = 0; rc = 0; }
        else {
            rc = -1;
            if (++g_wrong >= WRONG_RETIRE) new_code(); /* the TV shows the new one */
            else if (g_wrong % WRONG_LOCK == 0) { g_locked_until = now + LOCK_S; rc = -2; *wait_s = LOCK_S; }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}
void airtizen_phone_code(char *out, size_t capacity) { pthread_mutex_lock(&g_lock); snprintf(out, capacity, "%s", g_code); pthread_mutex_unlock(&g_lock); }
int airtizen_phone_token_ok(const char *value) {
    unsigned different = 0; size_t i; int ok;
    if (!value || strlen(value) != 32) return 0;
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < 32; ++i) different |= (unsigned char)value[i] ^ (unsigned char)g_token[i];
    ok = g_token[0] && !different; /* constant time over the token */
    pthread_mutex_unlock(&g_lock);
    return ok;
}
static int keep(char **slot, size_t *slot_size, const char *data, size_t size) {
    char *copy = malloc(size + 1);
    if (!copy || !size) { free(copy); return -1; }
    memcpy(copy, data, size); copy[size] = 0;
    pthread_mutex_lock(&g_lock); free(*slot); *slot = copy; *slot_size = size; pthread_mutex_unlock(&g_lock);
    return 0;
}
static size_t copy_out(char *slot, size_t slot_size, char **out) {
    size_t size;
    *out = NULL;
    pthread_mutex_lock(&g_lock);
    size = slot ? slot_size : 0;
    if (size && (*out = malloc(size))) memcpy(*out, slot, size); else size = 0;
    pthread_mutex_unlock(&g_lock);
    return size;
}
int airtizen_phone_set_page(const char *html, size_t size) { return keep(&g_page, &g_page_size, html, size); }
int airtizen_phone_set_ui(const char *json, size_t size) { return keep(&g_ui, &g_ui_size, json, size); }
size_t airtizen_phone_copy_page(char **out) { return copy_out(g_page, g_page_size, out); }
size_t airtizen_phone_copy_ui(char **out) { g_seen = time(NULL); return copy_out(g_ui, g_ui_size, out); }
int airtizen_phone_set_plot(const char *json, size_t size) { return keep(&g_plot, &g_plot_size, json, size); }
size_t airtizen_phone_take_plot(char **out) {
    size_t size;
    pthread_mutex_lock(&g_lock); *out = g_plot; size = g_plot ? g_plot_size : 0; g_plot = NULL; pthread_mutex_unlock(&g_lock);
    return size;
}
int airtizen_phone_click(const char *id) {
    const char *dot = id ? strchr(id, '.') : NULL, *p; size_t len;
    if (!dot || dot == id || !dot[1] || (len = strlen(id)) >= sizeof(g_clicks[0])) return -1;
    for (p = id; p < dot; ++p) if (!((*p >= 'a' && *p <= 'z') || *p == '-')) return -1;
    /* <panel>.<index>, eq.<band>.<gain> or tune.<front>.<rear>.<sub>.<flags>: up to four numbers of up to 3 digits. */
    {
        int digits = 0, fields = 1;
        for (p = dot + 1; *p; ++p) {
            if (*p == '.' && digits && fields < 4) { ++fields; digits = 0; continue; }
            if (*p < '0' || *p > '9' || ++digits > 3) return -1;
        }
        if (!digits) return -1;
    }
    pthread_mutex_lock(&g_lock);
    if (g_click_count == CLICKS) { pthread_mutex_unlock(&g_lock); return -1; }
    memcpy(g_clicks[g_click_count++], id, len + 1);
    pthread_mutex_unlock(&g_lock);
    return 0;
}
void airtizen_phone_pending(char *out, size_t capacity) {
    size_t o; int k;
    pthread_mutex_lock(&g_lock);
    o = (size_t)snprintf(out, capacity, "{\"clicks\":[");
    for (k = 0; k < g_click_count && o < capacity; ++k) o += (size_t)snprintf(out + o, capacity - o, "%s\"%s\"", k ? "," : "", g_clicks[k]);
    if (o < capacity) snprintf(out + o, capacity - o, "],\"active\":%s,\"code\":\"%s\",\"plot\":%s}", g_seen && time(NULL) - g_seen < 5 ? "true" : "false", g_code, g_plot ? "true" : "false");
    g_click_count = 0;
    pthread_mutex_unlock(&g_lock);
}
