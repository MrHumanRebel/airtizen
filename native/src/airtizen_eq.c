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
static int g_enabled, g_preamp, g_gains[AIRTIZEN_EQ_BANDS], g_match, g_loudness, g_boost;
static int g_mode, g_point_count, g_points[AIRTIZEN_EQ_POINTS][4];
static unsigned g_version = 1, g_track;
static double g_norm_db;

/* Audio-thread private state; only airtizen_eq_process touches it. */
static unsigned s_version, s_rate;
static int s_active;
static double s_preamp;
static unsigned s_count;
/* Up to 32 filters: graphic bands (0..31) or parametric points (32..63). */
static unsigned char s_band[AIRTIZEN_EQ_POINTS];
static biquad s_filter[AIRTIZEN_EQ_POINTS];
static double s_z[AIRTIZEN_EQ_POINTS][2][2];
static uint32_t s_seed = 0x1234567u;
static double s_boost = 1.0; /* volume boost before the limiter, linear */
static double s_match = 1.0; /* EQ loudness compensation, linear */
static int s_loudness;

/* ---- Loudness normalization (ITU-R BS.1770 / EBU R128 style) ----------------
 * K-weighted mean square in 100 ms steps, 400 ms blocks, absolute (-70 LUFS)
 * and relative (-10 LU) gates, integrated over the current track. The gain
 * only ever attenuates (a track louder than -14 LUFS is turned down; nothing
 * is turned up), is decided in the first 12 s of a track and then frozen for
 * the rest of it: quiet passages are never raised and a drop is never pulled
 * down. A new track starts at the previous track's gain. */
#define LOUD_TARGET -14.0
#define LOUD_BINS 800 /* -70.0 .. +10.0 LUFS in 0.1 dB */
static biquad s_kshelf, s_khigh;
static double s_kz[2][2][2];
static double s_sub[4], s_acc;
static unsigned s_sub_frames, s_sub_index, s_subs;
static unsigned s_hist[LOUD_BINS], s_blocks, s_track;
static double s_norm_db, s_norm_from, s_norm_to;

/* ---- Lookahead peak limiter --------------------------------------------------
 * 2 ms lookahead, ceiling -1 dBFS, stereo linked: the gain is already down when
 * a peak leaves the delay line, so nothing is clipped into a square wave. */
#define LIMIT_AHEAD 96
#define LIMIT_CEILING 0.8912509381337456 /* -1 dBFS */
static double s_delay[LIMIT_AHEAD][2], s_held, s_gain = 1.0, s_release;
static unsigned s_pos, s_hold;
static int s_bypassed = 1;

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
    int values[AIRTIZEN_EQ_BANDS + 5];
    unsigned count = 0;
    const char *cursor = csv;
    if (!csv) return -1;
    while (*cursor) {
        char *end;
        long value;
        if (count == AIRTIZEN_EQ_BANDS + 5) return -1;
        if (*cursor != '-' && (*cursor < '0' || *cursor > '9')) return -1;
        value = strtol(cursor, &end, 10);
        if (end == cursor || value < -1000 || value > 1000) return -1;
        values[count++] = (int)value;
        cursor = end;
        if (*cursor == ',') { ++cursor; if (!*cursor) return -1; }
        else if (*cursor) return -1;
    }
    if (count == AIRTIZEN_EQ_BANDS + 2) values[count++] = 0, values[count++] = 0;
    if (count == AIRTIZEN_EQ_BANDS + 4) values[count++] = 0;
    if (count != AIRTIZEN_EQ_BANDS + 5 || values[36] < 0 || values[36] > 120) return -1;
    if ((values[0] != 0 && values[0] != 1) || values[34] < 0 || values[34] > 1 || values[35] < 0 || values[35] > 1) return -1;
    pthread_mutex_lock(&g_lock); g_match = values[34]; g_loudness = values[35]; g_boost = values[36]; pthread_mutex_unlock(&g_lock);
    return airtizen_eq_set(values[0], values[1], values + 2);
}

int airtizen_eq_set_peq(const char *csv) {
    int values[2 + AIRTIZEN_EQ_POINTS * 4], i;
    unsigned count = 0;
    const char *cursor = csv;
    if (!csv) return -1;
    while (*cursor) {
        char *end; long value;
        if (count == sizeof(values) / sizeof(values[0])) return -1;
        if (*cursor != '-' && (*cursor < '0' || *cursor > '9')) return -1;
        value = strtol(cursor, &end, 10);
        if (end == cursor || value < -1000 || value > 22000) return -1;
        values[count++] = (int)value;
        cursor = end;
        if (*cursor == ',') { ++cursor; if (!*cursor) return -1; }
        else if (*cursor) return -1;
    }
    if (count < 2 || (values[0] != 0 && values[0] != 1) || values[1] < 0 || values[1] > AIRTIZEN_EQ_POINTS || count != 2u + (unsigned)values[1] * 4u) return -1;
    for (i = 0; i < values[1]; ++i) {
        const int *p = values + 2 + i * 4;
        if (p[0] < 0 || p[0] > 4 || p[1] < 10 || p[1] > 22000 || p[2] < -240 || p[2] > 120 || p[3] < 10 || p[3] > 2000) return -1;
    }
    pthread_mutex_lock(&g_lock);
    g_mode = values[0]; g_point_count = values[1];
    for (i = 0; i < values[1]; ++i) memcpy(g_points[i], values + 2 + i * 4, sizeof(g_points[i]));
    ++g_version;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

/* A point that changes nothing: a peak or shelf at 0 dB. */
static int point_flat(const int *p) { return p[0] <= 2 && p[2] == 0; }

void airtizen_eq_set_level(int match, int loudness) {
    pthread_mutex_lock(&g_lock);
    g_match = match ? 1 : 0; g_loudness = loudness ? 1 : 0; ++g_version;
    pthread_mutex_unlock(&g_lock);
}

void airtizen_eq_new_track(void) {
    pthread_mutex_lock(&g_lock); ++g_track; pthread_mutex_unlock(&g_lock);
}

double airtizen_eq_loudness_gain_db(void) {
    double value;
    pthread_mutex_lock(&g_lock); value = g_loudness ? g_norm_db : 0; pthread_mutex_unlock(&g_lock);
    return value;
}

int airtizen_eq_active(void) {
    int active = 0;
    unsigned i;
    pthread_mutex_lock(&g_lock);
    active = g_loudness || g_boost;
    if (g_enabled && !active) {
        active = g_preamp != 0;
        if (g_mode) for (i = 0; i < (unsigned)g_point_count && !active; ++i) active = !point_flat(g_points[i]);
        else for (i = 0; i < AIRTIZEN_EQ_BANDS && !active; ++i) active = g_gains[i] != 0;
    }
    pthread_mutex_unlock(&g_lock);
    return active;
}

void airtizen_eq_reset(void) {
    int zero[AIRTIZEN_EQ_BANDS];
    memset(zero, 0, sizeof(zero));
    pthread_mutex_lock(&g_lock); g_boost = 0; g_mode = 0; g_point_count = 0; pthread_mutex_unlock(&g_lock);
    airtizen_eq_set_level(0, 0);
    airtizen_eq_set(0, 0, zero);
}

/* RBJ cookbook filters: peak, low/high shelf (slope as Q), low/high pass. */
static void design(biquad *f, int type, double fc, double db, double q, double rate) {
    double a = pow(10.0, db / 40.0), w, cw, alpha, sa, b0, b1, b2, a0, a1, a2;
    if (fc > rate * 0.45) fc = rate * 0.45;
    w = 2.0 * M_PI * fc / rate; cw = cos(w); alpha = sin(w) / (2.0 * q); sa = 2.0 * sqrt(a) * alpha;
    switch (type) {
    case 1: b0 = a * ((a + 1) - (a - 1) * cw + sa); b1 = 2 * a * ((a - 1) - (a + 1) * cw); b2 = a * ((a + 1) - (a - 1) * cw - sa);
            a0 = (a + 1) + (a - 1) * cw + sa; a1 = -2 * ((a - 1) + (a + 1) * cw); a2 = (a + 1) + (a - 1) * cw - sa; break;
    case 2: b0 = a * ((a + 1) + (a - 1) * cw + sa); b1 = -2 * a * ((a - 1) + (a + 1) * cw); b2 = a * ((a + 1) + (a - 1) * cw - sa);
            a0 = (a + 1) - (a - 1) * cw + sa; a1 = 2 * ((a - 1) - (a + 1) * cw); a2 = (a + 1) - (a - 1) * cw - sa; break;
    case 3: b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = b0; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    case 4: b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = b0; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    default: b0 = 1 + alpha * a; b1 = -2 * cw; b2 = 1 - alpha * a; a0 = 1 + alpha / a; a1 = -2 * cw; a2 = 1 - alpha / a; break;
    }
    f->b0 = b0 / a0; f->b1 = b1 / a0; f->b2 = b2 / a0; f->a1 = a1 / a0; f->a2 = a2 / a0;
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

/* BS.1770 K-weighting at any rate: high shelf (+4 dB) and RLB high-pass. */
static void kweighting(double rate) {
    double k = tan(M_PI * 1681.974450955533 / rate), q = 0.7071752369554196;
    double vh = pow(10.0, 3.999843853973347 / 20.0), vb = pow(vh, 0.4996667741545416), a0 = 1.0 + k / q + k * k;
    s_kshelf.b0 = (vh + vb * k / q + k * k) / a0; s_kshelf.b1 = 2.0 * (k * k - vh) / a0; s_kshelf.b2 = (vh - vb * k / q + k * k) / a0;
    s_kshelf.a1 = 2.0 * (k * k - 1.0) / a0; s_kshelf.a2 = (1.0 - k / q + k * k) / a0;
    k = tan(M_PI * 38.13547087602444 / rate); q = 0.5003270373238773; a0 = 1.0 + k / q + k * k;
    s_khigh.b0 = 1.0; s_khigh.b1 = -2.0; s_khigh.b2 = 1.0;
    s_khigh.a1 = 2.0 * (k * k - 1.0) / a0; s_khigh.a2 = (1.0 - k / q + k * k) / a0;
}

/* Loudness change of the EQ curve on music: pink noise (equal energy per
 * octave) heard through K-weighting, summed over 20 Hz..20 kHz. Returns the
 * linear gain that brings the EQ'd signal back to the same loudness. */
static double compensation(double rate) {
    double in = 0, out = 0, top = rate * 0.45 < 20000.0 ? rate * 0.45 : 20000.0;
    unsigned i, b;
    for (i = 0; i < 240; ++i) {
        double hz = 20.0 * pow(top / 20.0, i / 239.0);
        double w = pow(10.0, (magnitude_db(&s_kshelf, hz, rate) + magnitude_db(&s_khigh, hz, rate)) / 10.0), eq = 0;
        for (b = 0; b < s_count; ++b) eq += magnitude_db(&s_filter[b], hz, rate);
        in += w; out += w * pow(10.0, eq / 10.0);
    }
    return sqrt(in / out);
}

static void reload(unsigned rate) {
    int enabled, preamp, gains[AIRTIZEN_EQ_BANDS], any = 0, match, loudness, boost, mode, points[AIRTIZEN_EQ_POINTS][4], point_count;
    double solved[AIRTIZEN_EQ_BANDS];
    unsigned i, version, count = 0;
    pthread_mutex_lock(&g_lock);
    enabled = g_enabled; preamp = g_preamp; version = g_version; match = g_match; loudness = g_loudness; boost = g_boost;
    memcpy(gains, g_gains, sizeof(gains));
    mode = g_mode; point_count = g_point_count; memcpy(points, g_points, sizeof(points));
    pthread_mutex_unlock(&g_lock);
    s_active = 0;
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) any |= gains[i] != 0;
    if (enabled && mode) {
        for (i = 0; i < (unsigned)point_count; ++i) {
            if (point_flat(points[i])) continue;
            design(&s_filter[count], points[i][0], points[i][1], points[i][2] / 10.0, points[i][3] / 100.0, (double)rate);
            if (s_band[count] != AIRTIZEN_EQ_BANDS + i) memset(s_z[count], 0, sizeof(s_z[count]));
            s_band[count++] = (unsigned char)(AIRTIZEN_EQ_BANDS + i);
        }
        s_active = count || preamp;
    } else if (enabled) {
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
    if (boost) s_active = 1;
    s_boost = pow(10.0, boost / 200.0);
    if (rate != s_rate) { memset(s_z, 0, sizeof(s_z)); memset(s_kz, 0, sizeof(s_kz)); kweighting((double)rate); }
    s_count = count; s_preamp = pow(10.0, preamp / 200.0);
    s_match = match && count ? compensation((double)rate) : 1.0;
    if (loudness && !s_loudness) { s_norm_db = s_norm_from = s_norm_to = 0; s_blocks = 0; memset(s_hist, 0, sizeof(s_hist)); }
    s_loudness = loudness;
    s_release = exp(-1.0 / (0.15 * rate)); /* 150 ms */
    s_version = version; s_rate = rate;
}

static double tpdf(void) {
    /* Two uniform variables, +/-1 LSB triangular dither. */
    double r1, r2;
    s_seed = s_seed * 1664525u + 1013904223u; r1 = (double)(s_seed >> 8) / 16777216.0;
    s_seed = s_seed * 1664525u + 1013904223u; r2 = (double)(s_seed >> 8) / 16777216.0;
    return r1 - r2;
}

/* Integrated loudness (LUFS) of the gated blocks so far; -99 when none. */
static double integrated(void) {
    double sum = 0, gate;
    unsigned i, n = 0, first;
    for (i = 0; i < LOUD_BINS; ++i) { n += s_hist[i]; sum += s_hist[i] * pow(10.0, (i * 0.1 - 70.0 + 0.691) / 10.0); }
    if (!n) return -99;
    gate = -0.691 + 10.0 * log10(sum / n) - 10.0;
    first = gate <= -70.0 ? 0 : (unsigned)((gate + 70.0) * 10.0 + 0.5);
    for (sum = 0, n = 0, i = first; i < LOUD_BINS; ++i) { n += s_hist[i]; sum += s_hist[i] * pow(10.0, (i * 0.1 - 70.0 + 0.691) / 10.0); }
    return n ? -0.691 + 10.0 * log10(sum / n) : -99;
}

/* One 100 ms step: close the 400 ms block and move the gain toward target. */
static void loudness_step(unsigned rate) {
    double block = (s_sub[0] + s_sub[1] + s_sub[2] + s_sub[3]) / (4.0 * rate / 10.0), lufs, want;
    unsigned track;
    pthread_mutex_lock(&g_lock); track = g_track; pthread_mutex_unlock(&g_lock);
    if (track != s_track) { s_track = track; s_blocks = 0; memset(s_hist, 0, sizeof(s_hist)); }
    if (s_subs >= 4 && block > 0) {
        lufs = -0.691 + 10.0 * log10(block);
        if (lufs > -70.0) { int bin = (int)((lufs + 70.0) * 10.0); s_hist[bin >= LOUD_BINS ? LOUD_BINS - 1 : bin]++; ++s_blocks; }
    }
    s_norm_from = s_norm_to;
    /* Measured music from 2 s to 12 s of the track sets the gain (moving at
     * most 1 dB/s, never above 0 dB, at most -12 dB); afterwards it holds. */
    if (s_blocks >= 20 && s_blocks <= 120) {
        want = LOUD_TARGET - integrated();
        if (want > 0.0) want = 0.0; else if (want < -12.0) want = -12.0;
        if (want > s_norm_db + 0.1) want = s_norm_db + 0.1;
        else if (want < s_norm_db - 0.1) want = s_norm_db - 0.1;
        s_norm_db = want;
    }
    s_norm_to = pow(10.0, s_norm_db / 20.0);
    pthread_mutex_lock(&g_lock); g_norm_db = s_norm_db; pthread_mutex_unlock(&g_lock);
}

void airtizen_eq_process(int16_t *samples, size_t frames, unsigned channels, unsigned rate, float volume) {
    size_t n;
    unsigned c, b, step;
    unsigned version;
    if (!samples || !frames || channels < 1 || channels > 2) return;
    pthread_mutex_lock(&g_lock); version = g_version; pthread_mutex_unlock(&g_lock);
    if (version != s_version || rate != s_rate) reload(rate);
    if (!s_active && !s_loudness) {
        /* Unchanged legacy path: identical output to the receiver before the EQ. */
        if (volume != 1.0f) for (n = 0; n < frames * channels; ++n) samples[n] = (int16_t)(samples[n] * volume);
        s_bypassed = 1;
        return;
    }
    /* Leaving bypass: the limiter's delay line must not replay old audio. */
    if (s_bypassed) { memset(s_delay, 0, sizeof(s_delay)); s_held = 0; s_hold = 0; s_gain = 1.0; s_bypassed = 0; }
    step = rate / 10;
    if (s_norm_to == 0) s_norm_from = s_norm_to = pow(10.0, s_norm_db / 20.0);
    while (frames) {
        /* Blocks of up to 256 frames: each filter runs over the whole block
         * with its state in registers (cheaper on the TV's in-order ARM). */
        static double work[2][256];
        size_t len = frames < 256 ? frames : 256;
        for (n = 0; n < len; ++n) {
            double norm = 1.0;
            if (s_loudness) {
                /* Measure the input as sent, before any gain. */
                for (c = 0; c < channels; ++c) {
                    double x = samples[n * channels + c] / 32768.0, y;
                    y = s_kshelf.b0 * x + s_kz[c][0][0]; s_kz[c][0][0] = s_kshelf.b1 * x - s_kshelf.a1 * y + s_kz[c][0][1]; s_kz[c][0][1] = s_kshelf.b2 * x - s_kshelf.a2 * y; x = y;
                    y = s_khigh.b0 * x + s_kz[c][1][0]; s_kz[c][1][0] = s_khigh.b1 * x - s_khigh.a1 * y + s_kz[c][1][1]; s_kz[c][1][1] = s_khigh.b2 * x - s_khigh.a2 * y;
                    s_acc += y * y * (channels == 1 ? 2.0 : 1.0); /* mono counts as both ears */
                }
                norm = s_norm_from + (s_norm_to - s_norm_from) * s_sub_frames / step;
                if (++s_sub_frames >= step) {
                    s_sub[s_sub_index] = s_acc; s_sub_index = (s_sub_index + 1) & 3; if (s_subs < 4) ++s_subs;
                    s_acc = 0; s_sub_frames = 0; loudness_step(rate);
                }
            }
            for (c = 0; c < channels; ++c) work[c][n] = samples[n * channels + c] * s_preamp * norm;
        }
        for (b = 0; b < s_count; ++b) {
            const double b0 = s_filter[b].b0, b1 = s_filter[b].b1, b2 = s_filter[b].b2, a1 = s_filter[b].a1, a2 = s_filter[b].a2;
            double l0 = s_z[b][0][0], l1 = s_z[b][0][1], r0 = s_z[b][1][0], r1 = s_z[b][1][1], *xl = work[0], *xr = work[1];
            if (channels == 2) for (n = 0; n < len; ++n) {
                /* Left and right are independent chains: they overlap in the pipeline. */
                double il = xl[n], ir = xr[n], yl = b0 * il + l0, yr = b0 * ir + r0;
                l0 = b1 * il - a1 * yl + l1; r0 = b1 * ir - a1 * yr + r1;
                l1 = b2 * il - a2 * yl; r1 = b2 * ir - a2 * yr;
                xl[n] = yl; xr[n] = yr;
            } else for (n = 0; n < len; ++n) {
                double il = xl[n], yl = b0 * il + l0;
                l0 = b1 * il - a1 * yl + l1; l1 = b2 * il - a2 * yl; xl[n] = yl;
            }
            s_z[b][0][0] = l0; s_z[b][0][1] = l1; s_z[b][1][0] = r0; s_z[b][1][1] = r1;
        }
        for (n = 0; n < len; ++n) {
            double frame[2], peak = 0, need;
            for (c = 0; c < channels; ++c) {
                frame[c] = work[c][n] * s_match * s_boost / 32768.0;
                if (fabs(frame[c]) > peak) peak = fabs(frame[c]);
            }
            /* Limiter: hold the loudest peak in the lookahead window, glide the
             * gain down over it (attack) and back up over 150 ms (release). */
            if (peak >= s_held) { s_held = peak; s_hold = LIMIT_AHEAD; }
            else if (s_hold) --s_hold;
            else s_held = peak > s_held * s_release ? peak : s_held * s_release;
            need = s_held > LIMIT_CEILING ? LIMIT_CEILING / s_held : 1.0;
            s_gain += (need - s_gain) * (need < s_gain ? 6.0 / LIMIT_AHEAD : 1.0 - s_release);
            for (c = 0; c < channels; ++c) {
                double x = s_delay[s_pos][c] * s_gain;
                s_delay[s_pos][c] = frame[c];
                if (x > LIMIT_CEILING) x = LIMIT_CEILING; else if (x < -LIMIT_CEILING) x = -LIMIT_CEILING;
                x = x * 32768.0 * volume + tpdf();
                x = x >= 0 ? floor(x + 0.5) : ceil(x - 0.5);
                samples[n * channels + c] = (int16_t)(x > 32767.0 ? 32767 : x < -32768.0 ? -32768 : x);
            }
            if (++s_pos == LIMIT_AHEAD) s_pos = 0;
        }
        samples += len * channels; frames -= len;
    }
    /* Flush denormals from the recursive state during silence. */
    for (b = 0; b < s_count; ++b) for (c = 0; c < 2; ++c) {
        if (fabs(s_z[b][c][0]) < 1e-20) s_z[b][c][0] = 0;
        if (fabs(s_z[b][c][1]) < 1e-20) s_z[b][c][1] = 0;
    }
    for (c = 0; c < 2; ++c) for (b = 0; b < 2; ++b) {
        if (fabs(s_kz[c][b][0]) < 1e-20) s_kz[c][b][0] = 0;
        if (fabs(s_kz[c][b][1]) < 1e-20) s_kz[c][b][1] = 0;
    }
}
