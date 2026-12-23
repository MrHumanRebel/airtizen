/* AC-3/DTS bitstream: IEC 61937 framing, burst rate, resampler quality. */
#include "airtizen_bitstream.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static size_t bursts, frames_out, front_n;
static int bad;
static double front[48000 * 3];
static int sink(const int16_t *burst, const int16_t *dry, const int16_t *f, size_t frames, void *opaque) {
    const char *format = opaque; size_t i, bits;
    uint16_t w[6]; for (i = 0; i < 6; ++i) w[i] = (uint16_t)burst[i];
    (void)dry;
    if (w[0] != 0xF872 || w[1] != 0x4E1F) ++bad;
    bits = w[3];
    if (!strcmp(format, "ac3")) {
        if (frames != 1536 || (w[2] & 0x1F) != 1 || w[4] != 0x0B77 || bits != 1792 * 8) ++bad; /* 448 kb/s */
    } else if (frames != 512 || w[2] != 11 || w[4] != 0x7FFE || w[5] != 0x8001 || bits == 0 || bits / 8 + 8 > 2048) ++bad;
    /* Everything after the payload is zero. */
    for (i = 4 + (bits / 8 + 1) / 2; i < frames * 2; ++i) if (burst[i]) { ++bad; break; }
    for (i = 0; i < frames && front_n < sizeof(front) / sizeof(*front); ++i) front[front_n++] = f[i * 2] / 32768.0;
    ++bursts; frames_out += frames;
    return 0;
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
    bursts = frames_out = front_n = 0; bad = 0;
    assert(!airtizen_bitstream_set(name) && airtizen_bitstream_wanted());
    for (i = 0; i < frames; i += 352) { size_t len = frames - i < 352 ? frames - i : 352; assert(!airtizen_bitstream_process(pcm + i * 2, pcm + i * 2, len, 2, rate, sink, (void *)format)); }
    /* 3 s of input is 144000 frames at 48 kHz, minus what is still buffered. */
    assert(!bad && frames_out > 144000 - 4096 && frames_out <= 144000);
    tone = residual(front + 4800, 96000);
    printf("%s from %u Hz: %zu bursts, 1 kHz residual %.1f dB\n", name, rate, bursts, tone);
    assert(tone < -80); /* 16-bit output limits this to about -95 dB */
    airtizen_bitstream_reset();
}
int main(void) {
    static int16_t one[4];
    assert(airtizen_bitstream_set("ac3-7.1") == -1 && airtizen_bitstream_set(NULL) == -1);
    assert(!airtizen_bitstream_set("pcm") && !airtizen_bitstream_wanted() && !strcmp(airtizen_bitstream_name(), "pcm"));
    assert(airtizen_bitstream_process(one, one, 2, 2, 44100, sink, "ac3") == -1); /* PCM selected: nothing to encode */
    run("ac3-2.1", "ac3", 44100);
    run("ac3-4.1", "ac3", 44100);
    run("dts-2.1", "dts", 44100);
    run("dts-4.1", "dts", 48000);
    assert(!airtizen_bitstream_set("ac3-4.1") && airtizen_bitstream_process(one, one, 2, 2, 32000, sink, "ac3") == -1);
    assert(!strcmp(airtizen_bitstream_name(), "ac3-4.1"));
    {
        int d, x;
        assert(airtizen_bitstream_tune(-1, 120) == -1 && airtizen_bitstream_tune(40001, 120) == -1);
        assert(airtizen_bitstream_tune(0, 39) == -1 && airtizen_bitstream_tune(0, 251) == -1);
        airtizen_bitstream_tuning(&d, &x); assert(d == 12000 && x == 120);
        assert(!airtizen_bitstream_tune(40000, 80)); airtizen_bitstream_tuning(&d, &x); assert(d == 40000 && x == 80);
        run("ac3-4.1", "ac3", 44100); /* longest delay, low crossover: still valid bursts */
        assert(!airtizen_bitstream_tune(12000, 120));
    }
    puts("bitstream: AC-3 and DTS bursts, rates and resampler passed");
    return 0;
}
