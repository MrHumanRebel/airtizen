#ifndef AIRTIZEN_TESTSIGNAL_H
#define AIRTIZEN_TESTSIGNAL_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Test signals for setting up the speakers: pink noise or a sine, -20 dBFS
 * RMS, 48 kHz, played through the output (and the Dolby/DTS upmix's time
 * alignment and polarity) without EQ, loudness or volume. channels:
 * 1 front left, 2 front right, 4 subwoofer, 8 rear left, 16 rear right
 * (PCM: 1 left, 2 right). Stops by itself after 10 minutes, or when an
 * AirPlay sender takes the output. */
enum { AIRTIZEN_TEST_OFF, AIRTIZEN_TEST_PINK, AIRTIZEN_TEST_SINE };
#define AIRTIZEN_TEST_LIMIT_S 600
/* signal: AIRTIZEN_TEST_*; hz 20..20000 (sine); channels 1..31. 0, or -1. */
int airtizen_test_signal(int signal, int hz, int channels);
/* {"signal":"off|pink|sine","hz":100,"channels":3} */
void airtizen_test_signal_json(char *out, size_t capacity);
/* The generator itself, for tests: frames of mono at 48 kHz. */
void airtizen_test_signal_render(float *out, size_t frames);
#ifdef __cplusplus
}
#endif
#endif
