#include "../native/include/airtizen_eq.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RATE 44100
#define FRAMES 44100

static int16_t buffer[FRAMES * 2], original[FRAMES * 2];

static void sine(double hz, double amplitude) {
    size_t i;
    for (i = 0; i < FRAMES; ++i) {
        int16_t v = (int16_t)lrint(amplitude * sin(2.0 * 3.14159265358979323846 * hz * i / RATE));
        buffer[i * 2] = v; buffer[i * 2 + 1] = v;
    }
    memcpy(original, buffer, sizeof(buffer));
}
static double rms(const int16_t *pcm, size_t from, size_t to) {
    double sum = 0; size_t i;
    for (i = from; i < to; ++i) sum += (double)pcm[i * 2] * pcm[i * 2];
    return sqrt(sum / (double)(to - from));
}
static double gain_db(double hz, const char *csv) {
    sine(hz, 4000);
    assert(airtizen_eq_set_csv(csv) == 0);
    airtizen_eq_process(buffer, FRAMES, 2, RATE, 1.0f);
    /* Ignore the filter's settling period. */
    return 20.0 * log10(rms(buffer, FRAMES / 2, FRAMES) / rms(original, FRAMES / 2, FRAMES));
}

int main(void) {
    int zero[AIRTIZEN_EQ_BANDS] = {0}, gains[AIRTIZEN_EQ_BANDS] = {0};
    char csv[512];
    unsigned i, band = 15;
    double measured;

    assert(fabs(airtizen_eq_center_hz(0) - 20.0) < 1e-9);
    assert(fabs(airtizen_eq_center_hz(31) - 20000.0) < 1e-6);

    /* Disabled or flat: bit-exact output (unity volume). */
    sine(1000, 12000);
    assert(airtizen_eq_set(1, 0, zero) == 0);
    assert(!airtizen_eq_active());
    airtizen_eq_process(buffer, FRAMES, 2, RATE, 1.0f);
    assert(!memcmp(buffer, original, sizeof(buffer)));
    gains[3] = 60;
    assert(airtizen_eq_set(0, 0, gains) == 0);
    assert(!airtizen_eq_active());
    airtizen_eq_process(buffer, FRAMES, 2, RATE, 1.0f);
    assert(!memcmp(buffer, original, sizeof(buffer)));

    /* Bypass keeps the legacy volume arithmetic exactly. */
    airtizen_eq_process(buffer, FRAMES, 2, RATE, 0.5f);
    for (i = 0; i < FRAMES * 2; ++i) assert(buffer[i] == (int16_t)(original[i] * 0.5f));

    /* +6 dB on one band boosts its centre by ~6 dB; distant bands stay flat. */
    snprintf(csv, sizeof(csv), "1,0");
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) snprintf(csv + strlen(csv), sizeof(csv) - strlen(csv), ",%d", i == band ? 60 : 0);
    measured = gain_db(airtizen_eq_center_hz(band), csv);
    printf("band %u (%.1f Hz) +6 dB measured %.3f dB\n", band, airtizen_eq_center_hz(band), measured);
    assert(fabs(measured - 6.0) < 0.15);
    measured = gain_db(airtizen_eq_center_hz(band) * 8.0, csv);
    assert(fabs(measured) < 0.2);
    assert(airtizen_eq_active());

    /* A smooth bass shelf lands on every slider value at its centre. */
    {
        int shape[AIRTIZEN_EQ_BANDS];
        unsigned probes[] = {0, 4, 8, 10, 12, 16, 24};
        for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) shape[i] = i < 6 ? 60 : i < 12 ? 60 - (int)(i - 5) * 10 : 0;
        snprintf(csv, sizeof(csv), "1,0");
        for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) snprintf(csv + strlen(csv), sizeof(csv) - strlen(csv), ",%d", shape[i]);
        for (i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
            measured = gain_db(airtizen_eq_center_hz(probes[i]), csv);
            printf("shelf band %u target %.1f measured %.3f dB\n", probes[i], shape[probes[i]] / 10.0, measured);
            assert(fabs(measured - shape[probes[i]] / 10.0) < 0.25);
        }
    }

    /* Preamp alone: -6 dB. */
    snprintf(csv, sizeof(csv), "1,-60");
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) strcat(csv, ",0");
    measured = gain_db(1000, csv);
    assert(fabs(measured + 6.0) < 0.05);

    /* Every band at +12 dB stays stable and clips safely. */
    snprintf(csv, sizeof(csv), "1,0");
    for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) strcat(csv, ",120");
    sine(60, 30000);
    assert(airtizen_eq_set_csv(csv) == 0);
    airtizen_eq_process(buffer, FRAMES, 2, RATE, 1.0f);
    for (i = 0; i < FRAMES * 2; ++i) assert(buffer[i] >= -32768 && buffer[i] <= 32767);

    /* Limiter: a +12 dB boost on a near-full-scale bass tone never exceeds
     * -1 dBFS and is not clipped flat (no run of identical peak samples). */
    {
        int16_t peak = 0; unsigned run = 0, longest = 0;
        for (i = 0; i < FRAMES * 2; i += 2) {
            int16_t v = buffer[i] < 0 ? (int16_t)-buffer[i] : buffer[i];
            if (v > peak) peak = v;
            run = i && buffer[i] == buffer[i - 2] ? run + 1 : 0; if (run > longest) longest = run;
        }
        printf("limiter peak %d (ceiling 29205), longest flat run %u\n", peak, longest);
        assert(peak <= 29207 && longest < 4);
    }

    /* Level match: +10 dB at 180-280 Hz and -12 dB at 1.2-6 kHz keep the
     * loudness of a pink-like multitone within 1 dB (the old auto headroom
     * left it several dB quieter). */
    {
        static int16_t tone[FRAMES * 2], copy[FRAMES * 2];
        double before, after;
        for (i = 0; i < FRAMES; ++i) {
            double v = 0; unsigned k;
            for (k = 0; k < 40; ++k) v += sin(2.0 * 3.14159265358979323846 * (30.0 * pow(500.0, k / 39.0)) * i / RATE + k * 1.7);
            tone[i * 2] = tone[i * 2 + 1] = (int16_t)lrint(v * 450.0);
        }
        snprintf(csv, sizeof(csv), "1,0");
        for (i = 0; i < AIRTIZEN_EQ_BANDS; ++i) {
            double hz = airtizen_eq_center_hz(i);
            snprintf(csv + strlen(csv), sizeof(csv) - strlen(csv), ",%d", hz >= 180 && hz <= 280 ? 100 : hz >= 1200 && hz <= 6000 ? -120 : 0);
        }
        strcat(csv, ",1,0");
        memcpy(copy, tone, sizeof(tone));
        assert(airtizen_eq_set_csv(csv) == 0);
        airtizen_eq_process(copy, FRAMES, 2, RATE, 1.0f);
        before = 20.0 * log10(rms(tone, FRAMES / 2, FRAMES)); after = 20.0 * log10(rms(copy, FRAMES / 2, FRAMES));
        printf("level match: in %.2f dB, out %.2f dB\n", before, after);
        assert(fabs(after - before) < 1.0);
    }

    /* Loudness: a -20 LUFS track is never raised; a -6 LUFS track is brought
     * down to -14 LUFS; once settled, neither a quiet passage nor a louder
     * drop later in the track moves the gain, so its dynamics stay. */
    {
        static int16_t block[4410 * 2];
        unsigned second, k;
        double settled;
        airtizen_eq_reset();
        assert(airtizen_eq_set_csv("0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1") == 0);
        assert(airtizen_eq_active());
        for (second = 0; second < 200; ++second) {
            for (k = 0; k < 4410; ++k) block[k * 2] = block[k * 2 + 1] = (int16_t)lrint(3277.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * k / RATE));
            airtizen_eq_process(block, 4410, 2, RATE, 1.0f);
        }
        printf("loudness gain for -20 LUFS: %.2f dB\n", airtizen_eq_loudness_gain_db());
        assert(airtizen_eq_loudness_gain_db() == 0.0);
        airtizen_eq_new_track();
        for (second = 0; second < 150; ++second) {
            for (k = 0; k < 4410; ++k) block[k * 2] = block[k * 2 + 1] = (int16_t)lrint(16384.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * k / RATE));
            airtizen_eq_process(block, 4410, 2, RATE, 1.0f);
        }
        settled = airtizen_eq_loudness_gain_db();
        printf("loudness gain for -6 LUFS: %.2f dB\n", settled);
        assert(fabs(settled + 8.0) < 0.6);
        for (second = 0; second < 40; ++second) {
            for (k = 0; k < 4410; ++k) block[k * 2] = block[k * 2 + 1] = (int16_t)lrint(4096.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * k / RATE));
            airtizen_eq_process(block, 4410, 2, RATE, 1.0f);
        }
        printf("after a 4 s quiet passage: %.2f dB\n", airtizen_eq_loudness_gain_db());
        assert(airtizen_eq_loudness_gain_db() == settled);
        for (second = 0; second < 40; ++second) {
            for (k = 0; k < 4410; ++k) block[k * 2] = block[k * 2 + 1] = (int16_t)lrint(32000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * k / RATE));
            airtizen_eq_process(block, 4410, 2, RATE, 1.0f);
        }
        printf("after a louder drop: %.2f dB\n", airtizen_eq_loudness_gain_db());
        assert(airtizen_eq_loudness_gain_db() == settled);
    }

    /* Malformed settings are rejected and leave the previous state. */
    assert(airtizen_eq_set_csv("") != 0);
    assert(airtizen_eq_set_csv("1,0,1") != 0);
    assert(airtizen_eq_set_csv("2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0") != 0);
    assert(airtizen_eq_set_csv("1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,") != 0);
    assert(airtizen_eq_set_csv("0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0") != 0);
    assert(airtizen_eq_set_csv("1,0,x,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0") != 0);
    assert(airtizen_eq_active());
    airtizen_eq_reset();
    assert(!airtizen_eq_active());
    puts("graphic EQ ok");

    /* Parametric EQ: only the user's points, in place of the 32 bands. */
    {
        static const char *on = "1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0";
        static const char *bands = "1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,120,0,0,0"; /* +12 dB at 13.6 kHz */
        int points;
        airtizen_eq_reset();
        assert(airtizen_eq_set_peq("1,0") == 0 && airtizen_eq_set_csv(bands) == 0);
        assert(!airtizen_eq_active()); /* no points: bit-exact, the bands are not used */
        sine(1000, 4000); airtizen_eq_process(buffer, FRAMES, 2, RATE, 1.0f);
        assert(!memcmp(buffer, original, sizeof(buffer)));
        assert(airtizen_eq_set_peq("1,1,0,1000,0,141") == 0 && !airtizen_eq_active()); /* a 0 dB peak changes nothing */
        assert(airtizen_eq_set_peq("1,1,0,1000,60,141") == 0 && airtizen_eq_active());
        measured = gain_db(1000, on); printf("PEQ peak 1 kHz +6 dB Q 1.41: %.3f dB\n", measured); assert(fabs(measured - 6.0) < 0.1);
        measured = gain_db(8000, on); assert(fabs(measured) < 0.3);
        measured = gain_db(13600, bands); assert(fabs(measured) < 0.3); /* the bands stay out while PEQ is chosen */
        assert(airtizen_eq_set_peq("1,2,1,100,60,71,2,10000,-60,71") == 0);
        measured = gain_db(30, on); printf("PEQ low shelf 30 Hz: %.3f dB\n", measured); assert(fabs(measured - 6.0) < 0.3);
        measured = gain_db(18000, on); printf("PEQ high shelf 18 kHz: %.3f dB\n", measured); assert(fabs(measured + 6.0) < 0.3);
        measured = gain_db(1000, on); assert(fabs(measured) < 0.5);
        assert(airtizen_eq_set_peq("1,1,4,80,0,71") == 0 && airtizen_eq_active()); /* high pass: no gain needed */
        measured = gain_db(20, on); printf("PEQ high pass 80 Hz at 20 Hz: %.2f dB\n", measured); assert(measured < -20.0);
        measured = gain_db(1000, on); assert(fabs(measured) < 0.1);
        assert(airtizen_eq_set_peq("1,1,3,5000,0,71") == 0);
        measured = gain_db(15000, on); assert(measured < -15.0);
        /* Back to the graphic EQ: the points stay kept but unused. */
        assert(airtizen_eq_set_peq("0,1,3,5000,0,71") == 0);
        measured = gain_db(15000, on); assert(fabs(measured) < 0.01);
        /* 32 points at most, every field in range, the count matching. */
        {
            static char big[2048]; size_t o = (size_t)snprintf(big, sizeof(big), "1,32");
            for (points = 0; points < 32; ++points) o += (size_t)snprintf(big + o, sizeof(big) - o, ",0,%d,-10,100", 30 + points * 500);
            assert(airtizen_eq_set_peq(big) == 0);
            big[2] = '3'; big[3] = '3'; /* "1,33" */
            assert(airtizen_eq_set_peq(big) != 0);
        }
        assert(airtizen_eq_set_peq("") != 0);
        assert(airtizen_eq_set_peq("2,0") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,60") != 0);
        assert(airtizen_eq_set_peq("1,1,5,1000,60,141") != 0);
        assert(airtizen_eq_set_peq("1,1,0,9,60,141") != 0);
        assert(airtizen_eq_set_peq("1,1,0,22001,60,141") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,121,141") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,-241,141") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,60,9") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,60,2001") != 0);
        assert(airtizen_eq_set_peq("1,1,0,1000,60,141,") != 0);
        airtizen_eq_reset();
        assert(!airtizen_eq_active());
        puts("parametric EQ ok");
    }
    return 0;
}
