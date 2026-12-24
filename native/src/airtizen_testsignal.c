#include "airtizen_testsignal.h"
#include "airtizen_core.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define RATE 48000
#define CHUNK 480 /* 10 ms */
#define LEVEL 0.1 /* -20 dBFS RMS */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static int g_signal, g_hz = 100, g_channels = 3, g_running, g_joinable;
static pthread_t g_thread;

/* Generator state; its own lock, as g_lock is taken inside. */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static double s_phase, s_pink[7], s_pink_scale;
static uint32_t s_seed = 0x9e3779b9u;
static int s_signal = -1, s_hz;

static double white(void) { s_seed = s_seed * 1664525u + 1013904223u; return (double)(int32_t)s_seed / 2147483648.0; }
/* Paul Kellet's pink filter (-3 dB per octave within 0.05 dB, 9 Hz..20 kHz). */
static double pink(void) {
    double w = white(), out;
    s_pink[0] = 0.99886 * s_pink[0] + w * 0.0555179; s_pink[1] = 0.99332 * s_pink[1] + w * 0.0750759;
    s_pink[2] = 0.96900 * s_pink[2] + w * 0.1538520; s_pink[3] = 0.86650 * s_pink[3] + w * 0.3104856;
    s_pink[4] = 0.55000 * s_pink[4] + w * 0.5329522; s_pink[5] = -0.7616 * s_pink[5] - w * 0.0168980;
    out = s_pink[0] + s_pink[1] + s_pink[2] + s_pink[3] + s_pink[4] + s_pink[5] + s_pink[6] + w * 0.5362;
    s_pink[6] = w * 0.115926;
    return out;
}
void airtizen_test_signal_render(float *out, size_t frames) {
    int signal, hz; size_t i;
    pthread_mutex_lock(&s_lock);
    pthread_mutex_lock(&g_lock); signal = g_signal; hz = g_hz; pthread_mutex_unlock(&g_lock);
    if (signal != s_signal || hz != s_hz) {
        if (signal == AIRTIZEN_TEST_PINK && s_signal != AIRTIZEN_TEST_PINK) {
            /* Measured, not assumed: the filter's RMS over 4 s of its own output sets the level. */
            double sum = 0; unsigned n;
            memset(s_pink, 0, sizeof(s_pink)); s_seed = 0x9e3779b9u;
            for (n = 0; n < RATE * 4; ++n) { double v = pink(); sum += v * v; }
            s_pink_scale = LEVEL / sqrt(sum / (RATE * 4));
        }
        s_signal = signal; s_hz = hz;
    }
    for (i = 0; i < frames; ++i) {
        double v = 0;
        if (signal == AIRTIZEN_TEST_PINK) { v = pink() * s_pink_scale; if (v > 0.999) v = 0.999; else if (v < -0.999) v = -0.999; }
        else if (signal == AIRTIZEN_TEST_SINE) { v = LEVEL * M_SQRT2 * sin(s_phase); s_phase += 2.0 * M_PI * hz / RATE; if (s_phase > 2.0 * M_PI) s_phase -= 2.0 * M_PI; }
        out[i] = (float)v;
    }
    pthread_mutex_unlock(&s_lock);
}

#define SWEEP_LEAD (RATE * 3)
#define SWEEP_SLOT (RATE * 22 / 10)
#define SWEEP_S 1.5
int airtizen_test_sweep_render(float *out, long at, int channels) {
    const double scale = SWEEP_S / log(8000.0 / 30.0);
    int round = channels & 24 ? 6 : 4, slot, position; long i, from;
    memset(out, 0, CHUNK * sizeof(*out));
    if (at < SWEEP_LEAD) return 1;
    slot = (int)((at - SWEEP_LEAD) / SWEEP_SLOT); position = slot % round; from = SWEEP_LEAD + (long)slot * SWEEP_SLOT;
    if (slot >= 2 * round) return 0;
    if (position == round - 1) return 1; /* the empty slot */
    for (i = 0; i < CHUNK; ++i) {
        double t = (double)(at + i - from) / RATE, edge;
        if (t >= SWEEP_S) break;
        edge = fmin(1, fmin(t / 0.02, (SWEEP_S - t) / 0.005));
        out[i] = (float)(LEVEL * M_SQRT2 * edge * sin(2 * M_PI * 30 * scale * (exp(t / scale) - 1)));
    }
    return 1 << position;
}

static uint64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
/* Real time, 10 ms at a time, through the receiver's own output. */
static void *run(void *unused) {
    float mono[CHUNK]; int16_t pcm[CHUNK * 2];
    uint64_t start = now_ms(), next = start; long at = 0;
    (void)unused;
    for (;;) {
        int signal, channels, i; struct timespec until; uint64_t now;
        pthread_mutex_lock(&g_lock);
        while ((now = now_ms()) < next && g_signal) {
            until.tv_sec = 0; until.tv_nsec = 0;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += (long)(next - now) * 1000000L; until.tv_sec += until.tv_nsec / 1000000000L; until.tv_nsec %= 1000000000L;
            pthread_cond_timedwait(&g_wake, &g_lock, &until);
        }
        if (g_signal && now - start > AIRTIZEN_TEST_LIMIT_S * 1000u) g_signal = AIRTIZEN_TEST_OFF;
        signal = g_signal; channels = g_channels;
        if (!signal) { g_running = 0; pthread_mutex_unlock(&g_lock); break; }
        pthread_mutex_unlock(&g_lock);
        if (signal != AIRTIZEN_TEST_SWEEP) { at = 0; airtizen_test_signal_render(mono, CHUNK); }
        else if (!(channels = airtizen_test_sweep_render(mono, at, channels))) {
            pthread_mutex_lock(&g_lock); if (g_signal == AIRTIZEN_TEST_SWEEP) g_signal = AIRTIZEN_TEST_OFF; pthread_mutex_unlock(&g_lock); continue;
        } else at += CHUNK;
        for (i = 0; i < CHUNK; ++i) {
            double v = floor(mono[i] * 32768.0 + 0.5);
            pcm[i * 2] = pcm[i * 2 + 1] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        if (airtizen_core_feed_test(pcm, CHUNK, channels)) { /* an AirPlay sender took the output */
            pthread_mutex_lock(&g_lock); g_signal = AIRTIZEN_TEST_OFF; g_running = 0; pthread_mutex_unlock(&g_lock); break;
        }
        next += CHUNK * 1000u / RATE;
        if (now_ms() > next + 200) next = now_ms(); /* fell behind (a stall): no burst to catch up */
    }
    airtizen_core_feed_end();
    return NULL;
}

int airtizen_test_signal(int signal, int hz, int channels) {
    int start = 0, join = 0;
    if (signal < AIRTIZEN_TEST_OFF || signal > AIRTIZEN_TEST_SWEEP || hz < 20 || hz > 20000 || channels < 1 || channels > 31) return -1;
    pthread_mutex_lock(&g_lock);
    if (!signal && g_running) join = 1;
    g_signal = signal; g_hz = hz; g_channels = channels;
    if (signal && !g_running) { g_running = 1; start = 1; }
    pthread_cond_broadcast(&g_wake);
    pthread_mutex_unlock(&g_lock);
    if (join && g_joinable) pthread_join(g_thread, NULL);
    if (join) g_joinable = 0;
    if (start) {
        if (g_joinable) pthread_join(g_thread, NULL); /* the last one ended by itself */
        g_joinable = 0;
        if (pthread_create(&g_thread, NULL, run, NULL)) { pthread_mutex_lock(&g_lock); g_signal = 0; g_running = 0; pthread_mutex_unlock(&g_lock); return -1; }
        g_joinable = 1;
    }
    return 0;
}
void airtizen_test_signal_json(char *out, size_t capacity) {
    static const char *names[] = { "off", "pink", "sine", "sweep" };
    pthread_mutex_lock(&g_lock);
    snprintf(out, capacity, "{\"signal\":\"%s\",\"hz\":%d,\"channels\":%d}", names[g_signal], g_hz, g_channels);
    pthread_mutex_unlock(&g_lock);
}
