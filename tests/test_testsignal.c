#include "../native/include/airtizen_testsignal.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The receiver's output, stubbed: counts what the generator sends. */
static volatile int fed, channels_seen, ended, refuse;
int airtizen_core_feed_test(const int16_t *pcm, size_t frames, int channels) { (void)pcm; if (refuse) return -1; fed += (int)frames; channels_seen = channels; return 0; }
void airtizen_core_feed_end(void) { ++ended; }

static double rms_db(int signal, int hz, double *low, double *high) {
    static float buf[48000 * 4];
    double sum = 0, lo = 0, hi = 0, a = 0, prev = 0; size_t i;
    assert(!airtizen_test_signal(signal, hz, 3));
    airtizen_test_signal_render(buf, 48000 * 4);
    for (i = 0; i < 48000 * 4; ++i) {
        sum += (double)buf[i] * buf[i];
        a += 0.013 * (buf[i] - a); lo += a * a;               /* one-pole low pass, ~100 Hz */
        hi += (buf[i] - prev) * (buf[i] - prev); prev = buf[i]; /* first difference: weights the top */
    }
    if (low) *low = lo; if (high) *high = hi;
    return 10 * log10(sum / (48000 * 4));
}

int main(void) {
    double db, lo_p, hi_p, lo_w, hi_w;
    char json[128];
    assert(airtizen_test_signal(4, 100, 3) == -1 && airtizen_test_signal(1, 19, 3) == -1 && airtizen_test_signal(1, 20001, 3) == -1);
    assert(airtizen_test_signal(1, 100, 0) == -1 && airtizen_test_signal(1, 100, 32) == -1);
    db = rms_db(AIRTIZEN_TEST_SINE, 100, NULL, NULL); printf("sine 100 Hz: %.2f dBFS RMS\n", db); assert(fabs(db + 20) < 0.05);
    db = rms_db(AIRTIZEN_TEST_PINK, 100, &lo_p, &hi_p); printf("pink: %.2f dBFS RMS\n", db); assert(fabs(db + 20) < 0.3);
    /* Pink, not white: far more of its power is low; a 10 kHz sine is mostly "high". */
    printf("pink low/high share: %.3f\n", lo_p / hi_p); assert(lo_p / hi_p > 0.2);
    rms_db(AIRTIZEN_TEST_SINE, 10000, &lo_w, &hi_w); assert(lo_w / hi_w < 0.01);
    /* Real time: about 100 chunks of 10 ms per second, to the chosen channels. */
    fed = 0; assert(!airtizen_test_signal(AIRTIZEN_TEST_PINK, 100, 4 | 1)); usleep(500000);
    printf("fed %d frames in 0.5 s\n", fed); assert(fed >= 48000 * 4 / 10 && fed <= 48000 * 6 / 10 && channels_seen == 5);
    airtizen_test_signal_json(json, sizeof(json)); assert(!strcmp(json, "{\"signal\":\"pink\",\"hz\":100,\"channels\":5}"));
    assert(!airtizen_test_signal(AIRTIZEN_TEST_OFF, 100, 5)); assert(ended == 1);
    airtizen_test_signal_json(json, sizeof(json)); assert(!strncmp(json, "{\"signal\":\"off\"", 15));
    /* An AirPlay sender takes the output: the signal stops by itself, and starts again on request. */
    refuse = 1; assert(!airtizen_test_signal(AIRTIZEN_TEST_SINE, 100, 3)); usleep(100000);
    airtizen_test_signal_json(json, sizeof(json)); assert(!strncmp(json, "{\"signal\":\"off\"", 15) && ended == 2);
    refuse = 0; fed = 0; assert(!airtizen_test_signal(AIRTIZEN_TEST_SINE, 100, 3)); usleep(100000); assert(fed > 0);
    assert(!airtizen_test_signal(AIRTIZEN_TEST_OFF, 100, 3));
    /* The alignment sweep: each speaker in its slot, twice, an empty slot between, then the end. */
    { static float s[480]; long at; int seen[32] = { 0 }, ch, last = -1, order[16], n = 0; double top = 0; int k;
      for (at = 0; (ch = airtizen_test_sweep_render(s, at, 31)); at += 480) {
          double p = 0; for (k = 0; k < 480; ++k) p = fmax(p, fabs(s[k]));
          if (p > 0) { ++seen[ch]; if (ch != last) { order[n++] = ch; last = ch; } } else if (at > 48000 * 3) last = -1;
          top = fmax(top, p);
      }
      assert(at == 48000 * 3 + 12L * 105600 && n == 10 && top > 0.14 && top < 0.1415);
      for (k = 0; k < 10; ++k) assert(order[k] == 1 << k % 5);
      assert(seen[1] == 300 && seen[4] == 300);
      for (at = 0; airtizen_test_sweep_render(s, at, 7); at += 480) {}
      assert(at == 48000 * 3 + 8L * 105600); }
    assert(!airtizen_test_signal(AIRTIZEN_TEST_SWEEP, 100, 7)); usleep(100000);
    airtizen_test_signal_json(json, sizeof(json)); assert(!strncmp(json, "{\"signal\":\"sweep\"", 17));
    assert(!airtizen_test_signal(AIRTIZEN_TEST_OFF, 100, 3));
    puts("test signals ok");
    return 0;
}
