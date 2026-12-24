/* AC-3/DTS stream: fMP4 init and fragments, frame rate, resampler quality. */
#include "airtizen_bitstream.h"
#include "airtizen_testsignal.h"
#include <assert.h>
void airtizen_bitstream_test_mix(float l, float r, float out[6]);
void airtizen_bitstream_test_clear(void);
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static size_t frames_out, front_n;
static int bad;
static double front[48000 * 3];
static const char *dump_dir;
static int sink(const int16_t *dry, const int16_t *f, size_t frames, void *opaque) {
    const char *format = opaque; size_t i;
    (void)dry;
    if (frames != (strcmp(format, "dts") ? 1536U : 512U)) ++bad;
    for (i = 0; i < frames && front_n < sizeof(front) / sizeof(*front); ++i) front[front_n++] = f[i * 2] / 32768.0;
    frames_out += frames;
    return 0;
}
static unsigned be32(const uint8_t *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
/* The page's view: an init segment (ftyp, moov) and 256 ms fragments (moof,
 * mdat), each fragment carrying codec frames. Optionally written to a file. */
static size_t check_stream(const char *name, const char *format) {
    unsigned generation, g2; unsigned long long start, latest, seq; char mime[48]; uint8_t *data; size_t size, count = 0;
    FILE *out = NULL;
    assert(airtizen_bitstream_stream(&generation, &start, &latest, mime, sizeof(mime)));
    assert(!strcmp(mime, format));
    assert(start == 1 && latest >= 10); /* 3 s in 256 ms fragments */
    size = airtizen_bitstream_copy(1, 0, &data, &g2);
    assert(size > 16 && g2 == generation && !memcmp(data + 4, "ftyp", 4) && !memcmp(data + be32(data) + 4, "moov", 4));
    if (dump_dir) { char path[512]; snprintf(path, sizeof(path), "%s/%s-%s.mp4", dump_dir, name, format); out = fopen(path, "wb"); assert(out); fwrite(data, 1, size, out); }
    free(data);
    for (seq = start; seq <= latest; ++seq) {
        size = airtizen_bitstream_copy(0, seq, &data, &g2);
        assert(size > 16 && g2 == generation && !memcmp(data + 4, "moof", 4) && !memcmp(data + be32(data) + 4, "mdat", 4));
        /* The first codec frame in mdat: AC-3 sync 0x0B77, DTS 0x7FFE8001. */
        { const uint8_t *m = data + be32(data) + 8;
          if (!strcmp(format, "dts")) assert(be32(m) == 0x7FFE8001U); else assert(m[0] == 0x0B && m[1] == 0x77); } /* AC-3 and E-AC-3 */
        if (out) fwrite(data, 1, size, out);
        free(data); ++count;
    }
    assert(!airtizen_bitstream_copy(0, latest + 1, &data, &g2) && !data);
    {   /* The visualizer tap follows the reported play position. */
        static int16_t dry[1024], fr[4800 * 2]; size_t got, i, peak = 0;
        assert(!airtizen_bitstream_tap(dry, 1024, fr, 4800, &got)); /* nothing reported yet */
        airtizen_bitstream_position(generation + 1, 1000); assert(!airtizen_bitstream_tap(dry, 1024, fr, 4800, &got));
        airtizen_bitstream_position(generation, 1000);
        assert(airtizen_bitstream_tap(dry, 1024, fr, 4800, &got) == 1024 && got == 4800);
        for (i = 0; i < 1024; ++i) if ((size_t)abs(dry[i]) > peak) peak = (size_t)abs(dry[i]);
        assert(peak > 15000 && peak < 17000); /* the 1 kHz tone at half scale */
        assert(airtizen_bitstream_tap(dry, 1024, fr, 4800, &got) == 1024 && got < 480); /* only what played since */
    }
    if (out) fclose(out);
    return count;
}
/* Level of everything that is not the 1 kHz tone, relative to the tone (dB). */
static double residual(const double *x, size_t n) {
    double c = 0, s = 0, a, b, e = 0, t = 0; size_t i;
    for (i = 0; i < n; ++i) { c += x[i] * cos(2 * M_PI * 1000 * i / 48000.0); s += x[i] * sin(2 * M_PI * 1000 * i / 48000.0); }
    a = 2 * c / n; b = 2 * s / n;
    for (i = 0; i < n; ++i) { double y = a * cos(2 * M_PI * 1000 * i / 48000.0) + b * sin(2 * M_PI * 1000 * i / 48000.0); e += (x[i] - y) * (x[i] - y); t += y * y; }
    return 10 * log10(e / t);
}
static void run(const char *name, const char *format, unsigned rate) {
    static int16_t pcm[48000 * 2 * 3];
    size_t n, frames = rate * 3, i;
    double tone;
    for (n = 0; n < frames; ++n) { int16_t v = (int16_t)lrint(0.5 * 32767 * sin(2 * M_PI * 1000.0 * n / rate)); pcm[n * 2] = pcm[n * 2 + 1] = v; }
    frames_out = front_n = 0; bad = 0;
    assert(!airtizen_bitstream_set(name) && airtizen_bitstream_wanted());
    for (i = 0; i < frames; i += 352) { size_t len = frames - i < 352 ? frames - i : 352; assert(!airtizen_bitstream_process(pcm + i * 2, pcm + i * 2, len, 2, rate, sink, (void *)format)); }
    /* 3 s of input is 144000 frames at 48 kHz, minus what is still buffered. */
    assert(!bad && frames_out > 144000 - 4096 && frames_out <= 144000);
    tone = residual(front + 4800, 96000);
    printf("%s from %u Hz: %zu fragments, 1 kHz residual %.1f dB\n", name, rate, check_stream(name, format), tone);
    assert(tone < -80); /* 16-bit output limits this to about -95 dB */
    airtizen_bitstream_reset();
    { unsigned g; unsigned long long a, b; char m[48]; assert(!airtizen_bitstream_stream(&g, &a, &b, m, sizeof(m))); }
}
/* <format> <channels> <Hz> <file> [<front> <rear> <sub> level <slope>]: 3 s of a test signal, for test_channels.py to decode. */
static int write_route(char **argv) {
    static int16_t pcm[480 * 2]; int channels = atoi(argv[2]), i, k; long t = 0; double hz = atof(argv[3]);
    unsigned g; unsigned long long seq, last; char mime[48]; uint8_t *data; size_t size; FILE *out = fopen(argv[4], "wb");
    assert(out && !airtizen_bitstream_set(argv[1]));
    for (i = 0; i < 300; ++i) {
        for (k = 0; k < 480; ++k, ++t) pcm[k * 2] = pcm[k * 2 + 1] = (int16_t)lrint(32767 * 0.1 * sqrt(2) * sin(2 * M_PI * hz * t / 48000));
        airtizen_bitstream_route(channels);
        assert(!airtizen_bitstream_process(pcm, pcm, 480, 2, 48000, sink, "ac3"));
    }
    assert(airtizen_bitstream_stream(&g, &seq, &last, mime, sizeof(mime)));
    size = airtizen_bitstream_copy(1, 0, &data, &g); fwrite(data, 1, size, out); free(data);
    for (; seq <= last; ++seq) { size = airtizen_bitstream_copy(0, seq, &data, &g); fwrite(data, 1, size, out); free(data); }
    return fclose(out);
}
/* sweep <format> <file>: the speaker alignment sweep, for test_gui.py to decode and measure. */
int airtizen_core_feed_test(const int16_t *pcm, size_t frames, int channels) { (void)pcm; (void)frames; (void)channels; return -1; }
void airtizen_core_feed_end(void) {}
static int write_sweep(char **argv) {
    float mono[480]; int16_t pcm[960]; long at; int route, k; unsigned g; unsigned long long first, last, next = 0; char mime[48]; uint8_t *data; size_t size; FILE *out = fopen(argv[3], "wb");
    assert(out && !airtizen_bitstream_set(argv[2]));
    for (at = 0; (route = airtizen_test_sweep_render(mono, at, 31)); at += 480) {
        for (k = 0; k < 480; ++k) pcm[k * 2] = pcm[k * 2 + 1] = (int16_t)lrint(mono[k] * 32767);
        airtizen_bitstream_route(route);
        assert(!airtizen_bitstream_process(pcm, pcm, 480, 2, 48000, sink, "ac3"));
        if (!airtizen_bitstream_stream(&g, &first, &last, mime, sizeof(mime))) continue;
        if (!next) { size = airtizen_bitstream_copy(1, 0, &data, &g); fwrite(data, 1, size, out); free(data); next = first; }
        for (; next <= last; ++next) { size = airtizen_bitstream_copy(0, next, &data, &g); fwrite(data, 1, size, out); free(data); }
    }
    return fclose(out);
}
int main(int argc, char **argv) {
    static int16_t one[4];
    if (argc == 4 && !strcmp(argv[1], "sweep")) return write_sweep(argv);
    if (argc == 9) assert(!airtizen_bitstream_set_slope(atoi(argv[8])) && !airtizen_bitstream_levels(atoi(argv[5]), atoi(argv[6]), atoi(argv[7])));
    if (argc == 5 || argc == 9) return write_route(argv);
    assert(airtizen_bitstream_levels(-121, 0, 0) == -1 && airtizen_bitstream_levels(0, 61, 0) == -1 && airtizen_bitstream_levels(0, 0, 61) == -1);
    assert(airtizen_bitstream_set_slope(36) == -1 && airtizen_bitstream_slope() == 24);
    dump_dir = argc > 1 ? argv[1] : NULL;
    assert(airtizen_bitstream_set("ac3-7.1") == -1 && airtizen_bitstream_set(NULL) == -1);
    assert(!airtizen_bitstream_set("pcm") && !airtizen_bitstream_wanted() && !strcmp(airtizen_bitstream_name(), "pcm"));
    assert(airtizen_bitstream_process(one, one, 2, 2, 44100, sink, "ac3") == -1); /* PCM selected: nothing to encode */
    run("ac3-2.1", "ac3", 44100);
    run("ac3-4.1", "ac3", 44100);
    /* The other Dolby Digital packings: AC-3 in mp4a, and E-AC-3. */
    assert(airtizen_bitstream_variant(3) == -1 && airtizen_bitstream_variant(-1) == -1);
    assert(!airtizen_bitstream_variant(1)); run("ac3-4.1", "ac3-mp4a", 44100);
    assert(!airtizen_bitstream_variant(2)); run("ac3-2.1", "eac3", 44100);
    assert(!airtizen_bitstream_variant(0));
    run("dts-2.1", "dts", 44100);
    run("dts-4.1", "dts", 48000);
    assert(!airtizen_bitstream_set("ac3-4.1") && airtizen_bitstream_process(one, one, 2, 2, 32000, sink, "ac3") == -1);
    assert(!strcmp(airtizen_bitstream_name(), "ac3-4.1"));
    {
        int d, x;
        assert(airtizen_bitstream_tune(-1, 120) == -1 && airtizen_bitstream_tune(40001, 120) == -1);
        assert(airtizen_bitstream_tune(0, 59) == -1 && airtizen_bitstream_tune(0, 121) == -1);
        airtizen_bitstream_tuning(&d, &x); assert(d == 12000 && x == 120);
        assert(!airtizen_bitstream_tune(40000, 80)); airtizen_bitstream_tuning(&d, &x); assert(d == 40000 && x == 80);
        run("ac3-4.1", "ac3", 44100); /* longest delay, low crossover: still a valid stream */
        assert(!airtizen_bitstream_tune(12000, 120));
    }
    {
        /* Time alignment: an impulse reaches each channel after its delay, the rears after front + rear. */
        int f, s, p, first[6], sign[6], c, n;
        float out[6];
        assert(airtizen_bitstream_align(-1, 0, 0) == -1 && airtizen_bitstream_align(20001, 0, 0) == -1);
        assert(airtizen_bitstream_align(0, 20001, 0) == -1 && airtizen_bitstream_align(0, 0, 4) == -1);
        airtizen_bitstream_alignment(&f, &s, &p); assert(f == 0 && s == 0 && p == 0);
        assert(!airtizen_bitstream_align(3000, 1000, 3) && !airtizen_bitstream_tune(4000, 120));
        airtizen_bitstream_alignment(&f, &s, &p); assert(f == 3000 && s == 1000 && p == 3);
        for (c = 0; c < 6; ++c) first[c] = -1;
        airtizen_bitstream_test_clear();
        for (n = 0; n < 2000; ++n) {
            airtizen_bitstream_test_mix(n ? 0.0f : 0.5f, 0.0f, out); /* left only: both fronts' sum and the left rear */
            for (c = 0; c < 6; ++c) if (first[c] < 0 && out[c] != 0.0f) { first[c] = n; sign[c] = out[c] > 0 ? 1 : -1; }
        }
        printf("aligned at 48 kHz: front %d, sub %d, left rear %d, right rear %d samples\n", first[0], first[3], first[4], first[5]);
        assert(first[0] == 144 && first[1] == -1);   /* 3 ms; the right front gets nothing from the left */
        assert(first[3] == 48);                      /* 1 ms */
        assert(first[4] == 144 + 192);               /* 3 + 4 ms */
        assert(first[5] == 144 + 192 + 144);         /* the right rear 3 ms after the left */
        assert(sign[0] == 1 && sign[3] == -1 && sign[4] == -1); /* rear and sub inverted */
        /* A test signal to front left and subwoofer only, through the same delays and polarity. */
        for (c = 0; c < 6; ++c) first[c] = -1;
        airtizen_bitstream_test_clear(); airtizen_bitstream_route(1 | 4);
        for (n = 0; n < 2000; ++n) {
            airtizen_bitstream_test_mix(n ? 0.0f : 0.5f, n ? 0.0f : 0.5f, out);
            for (c = 0; c < 6; ++c) if (first[c] < 0 && out[c] != 0.0f) { first[c] = n; sign[c] = out[c] > 0 ? 1 : -1; }
            if (n == 144) assert(fabsf(out[0] - 0.5f) < 0.02f); /* the fronts' test level is the signal itself, less its bass */
        }
        assert(first[0] == 144 && first[1] == -1 && first[3] == 48 && sign[3] == -1 && first[4] == -1 && first[5] == -1);
        airtizen_bitstream_route(8 | 16);
        for (c = 0; c < 6; ++c) first[c] = -1;
        airtizen_bitstream_test_clear();
        for (n = 0; n < 2000; ++n) {
            airtizen_bitstream_test_mix(n ? 0.0f : 0.5f, 0.0f, out);
            for (c = 0; c < 6; ++c) if (first[c] < 0 && out[c] != 0.0f) { first[c] = n; sign[c] = out[c] > 0 ? 1 : -1; }
            if (n == 336) assert(fabsf(out[4] + 0.5f) < 0.02f); /* rears at the same level, inverted */
        }
        assert(first[0] == -1 && first[3] == -1 && first[4] == 336 && first[5] == 480);
        airtizen_bitstream_route(0);
        assert(!airtizen_bitstream_align(0, 0, 0) && !airtizen_bitstream_tune(12000, 120));
    }
    puts("bitstream: AC-3 and DTS fMP4 streams, rates and resampler passed");
    return 0;
}
