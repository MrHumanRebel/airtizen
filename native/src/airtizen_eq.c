#include "airtizen_eq.h"
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { double b0, b1, b2, a1, a2; } biquad;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
/* Requested settings (HTTP thread) and the copy used by the audio thread. */
static int g_enabled, g_preamp, g_gains[AIRTIZEN_EQ_BANDS];
static unsigned g_version = 1;

/* Audio-thread private state; only airtizen_eq_process touches it. */
static unsigned s_version, s_rate;
static int s_active;
static double s_preamp;
static unsigned s_count;
static unsigned char s_band[AIRTIZEN_EQ_BANDS];
static biquad s_filter[AIRTIZEN_EQ_BANDS];
static double s_z[AIRTIZEN_EQ_BANDS][2][2];
static uint32_t s_seed = 0x1234567u;

double airtizen_eq_center_hz(unsigned band) {
    if (band >= AIRTIZEN_EQ_BANDS) return 0;
    return 20.0 * pow(1000.0, (double)band / (AIRTIZEN_EQ_BANDS - 1));
}

static int clamp(int value, int low, int high) { return value < low ? low : value > high ? high : value; }

int airtizen_eq_set(int enabled, int preamp_tenths, const int gains_tenths[AIRTIZEN_EQ_BANDS]) {
    unsigned i;
    if (!gains_tenths) return -1;
    pthread_mutex_lock(&g_lock);
    g_enabled = enabled ? 1 : 0;
    g_preamp = clamp(preamp_tenths, -240, 120);
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) g_gains[i] = clamp(gains_tenths[i], -120, 120);
    ++g_version;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

int airtizen_eq_set_csv(const char *csv) {
    int values[AIRTIZEN_EQ_BANDS + 2];
    unsigned count = 0;
    const char *cursor = csv;
    if (!csv) return -1;
    while (*cursor) {
        char *end;
        long value;
        if (count == AIRTIZEN_EQ_BANDS + 2) return -1;
        if (*cursor != '-' && (*cursor < '0' || *cursor > '9')) return -1;
        value = strtol(cursor, &end, 10);
        if (end == cursor || value < -1000 || value > 1000) return -1;
        values[count++] = (int)value;
        cursor = end;
        if (*cursor == ',') { ++cursor; if (!*cursor) return -1; }
        else if (*cursor) return -1;
    }
    if (count != AIRTIZEN_EQ_BANDS + 2 || (values[0] != 0 && values[0] != 1)) return -1;
    return airtizen_eq_set(values[0], values[1], values + 2);
}

int airtizen_eq_active(void) {
    int active = 0;
    unsigned i;
    pthread_mutex_lock(&g_lock);
    if (g_enabled) {
        active = g_preamp != 0;
        for (i = 0; i < AIRTIZEN_EQ_BANDS && !active; ++i) active = g_gains[i] != 0;
    }
    pthread_mutex_unlock(&g_lock);
    return active;
}

void airtizen_eq_reset(void) {
    int zero[AIRTIZEN_EQ_BANDS];
    memset(zero, 0, sizeof(zero));
    airtizen_eq_set(0, 0, zero);
}

/* RBJ peaking filter with constant Q matched to the 32-band spacing. */
static void peaking(biquad *f, double fc, double db, double rate) {
    const double octaves = log2(1000.0) / (AIRTIZEN_EQ_BANDS - 1);
    const double q = sqrt(pow(2.0, octaves)) / (pow(2.0, octaves) - 1.0);
    double a = pow(10.0, db / 40.0), w, alpha, cw, a0;
    if (fc > rate * 0.45) fc = rate * 0.45;
    w = 2.0 * M_PI * fc / rate; cw = cos(w); alpha = sin(w) / (2.0 * q);
    a0 = 1.0 + alpha / a;
    f->b0 = (1.0 + alpha * a) / a0; f->b1 = -2.0 * cw / a0; f->b2 = (1.0 - alpha * a) / a0;
    f->a1 = -2.0 * cw / a0; f->a2 = (1.0 - alpha / a) / a0;
}

static double magnitude_db(const biquad *f, double hz, double rate) {
    double w = 2.0 * M_PI * hz / rate, c1 = cos(w), s1 = sin(w), c2 = cos(2.0 * w), s2 = sin(2.0 * w);
    double nr = f->b0 + f->b1 * c1 + f->b2 * c2, ni = -(f->b1 * s1 + f->b2 * s2);
    double dr = 1.0 + f->a1 * c1 + f->a2 * c2, di = -(f->a1 * s1 + f->a2 * s2);
    return 10.0 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
}

/* Neighbouring constant-Q bands overlap, so raw slider gains overshoot.
 * Iteratively correct the filter gains until the summed response matches
 * each slider at its centre frequency (accurate graphic EQ). */
#define AIRTIZEN_EQ_ITERATIONS 8
static void solve(const int gains[AIRTIZEN_EQ_BANDS], double rate, double out[AIRTIZEN_EQ_BANDS]) {
    double target[AIRTIZEN_EQ_BANDS], centre[AIRTIZEN_EQ_BANDS];
    biquad filter;
    unsigned i, j, pass;
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) {
        out[i] = target[i] = gains[i] / 10.0;
        centre[i] = airtizen_eq_center_hz(i);
        if (centre[i] > rate * 0.45) centre[i] = rate * 0.45;
    }
    for (pass = 0; pass < AIRTIZEN_EQ_ITERATIONS; ++pass) {
        double sum[AIRTIZEN_EQ_BANDS];
        memset(sum, 0, sizeof(sum));
        for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) {
            if (out[i] == 0) continue;
            peaking(&filter, airtizen_eq_center_hz(i), out[i], rate);
            for (j = 0; j < AIRTIZEN_EQ_BANDS; ++j) sum[j] += magnitude_db(&filter, centre[j], rate);
        }
        for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) {
            out[i] += target[i] - sum[i];
            if (out[i] > 24.0) out[i] = 24.0; else if (out[i] < -24.0) out[i] = -24.0;
        }
    }
}

static void reload(unsigned rate) {
    int enabled, preamp, gains[AIRTIZEN_EQ_BANDS], any = 0;
    double solved[AIRTIZEN_EQ_BANDS];
    unsigned i, version, count = 0;
    pthread_mutex_lock(&g_lock);
    enabled = g_enabled; preamp = g_preamp; version = g_version;
    memcpy(gains, g_gains, sizeof(gains));
    pthread_mutex_unlock(&g_lock);
    s_active = 0;
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) any |= gains[i] != 0;
    if (enabled) {
        if (any) solve(gains, (double)rate, solved);
        for (i = 0; any && i < AIRTIZEN_EQ_BANDS; ++i) {
            if (fabs(solved[i]) < 0.005) continue;
            peaking(&s_filter[count], airtizen_eq_center_hz(i), solved[i], (double)rate);
            /* Keep filter memory for bands that stay active: no click on slider moves. */
            if (s_band[count] != i) memset(s_z[count], 0, sizeof(s_z[count]));
            s_band[count++] = (unsigned char)i;
        }
        s_active = count || preamp;
    }
    if (rate != s_rate) memset(s_z, 0, sizeof(s_z));
    s_count = count; s_preamp = pow(10.0, preamp / 200.0);
    s_version = version; s_rate = rate;
}

static double tpdf(void) {
    /* Two uniform variables, +/-1 LSB triangular dither. */
    double r1, r2;
    s_seed = s_seed * 1664525u + 1013904223u; r1 = (double)(s_seed >> 8) / 16777216.0;
    s_seed = s_seed * 1664525u + 1013904223u; r2 = (double)(s_seed >> 8) / 16777216.0;
    return r1 - r2;
}

void airtizen_eq_process(int16_t *samples, size_t frames, unsigned channels, unsigned rate, float volume) {
    size_t n;
    unsigned c, b;
    unsigned version;
    if (!samples || !frames || channels < 1 || channels > 2) return;
    pthread_mutex_lock(&g_lock); version = g_version; pthread_mutex_unlock(&g_lock);
    if (version != s_version || rate != s_rate) reload(rate);
    if (!s_active) {
        /* Unchanged legacy path: identical output to the receiver before the EQ. */
        if (volume != 1.0f) for (n = 0; n < frames * channels; ++n) samples[n] = (int16_t)(samples[n] * volume);
        return;
    }
    for (n = 0; n < frames; ++n) {
        for (c = 0; c < channels; ++c) {
            double x = samples[n * channels + c] * s_preamp, y;
            for (b = 0; b < s_count; ++b) {
                const biquad *f = &s_filter[b];
                double *z = s_z[b][c];
                y = f->b0 * x + z[0];
                z[0] = f->b1 * x - f->a1 * y + z[1];
                z[1] = f->b2 * x - f->a2 * y;
                x = y;
            }
            x = x * volume + tpdf();
            x = x >= 0 ? floor(x + 0.5) : ceil(x - 0.5);
            samples[n * channels + c] = (int16_t)(x > 32767.0 ? 32767 : x < -32768.0 ? -32768 : x);
        }
    }
    /* Flush denormals from the recursive state during silence. */
    for (b = 0; b < s_count; ++b) for (c = 0; c < 2; ++c) {
        if (fabs(s_z[b][c][0]) < 1e-20) s_z[b][c][0] = 0;
        if (fabs(s_z[b][c][1]) < 1e-20) s_z[b][c][1] = 0;
    }
}
