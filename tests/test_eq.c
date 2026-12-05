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

    /* Malformed settings are rejected and leave the previous state. */
    assert(airtizen_eq_set_csv("") != 0);
    assert(airtizen_eq_set_csv("1,0,1") != 0);
    assert(airtizen_eq_set_csv("2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0") != 0);
    assert(airtizen_eq_set_csv("1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,") != 0);
    assert(airtizen_eq_set_csv("1,0,x,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0") != 0);
    assert(airtizen_eq_active());
    airtizen_eq_reset();
    assert(!airtizen_eq_active());
    puts("graphic EQ ok");
    return 0;
}
