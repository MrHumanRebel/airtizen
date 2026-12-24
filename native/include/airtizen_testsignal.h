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
enum { AIRTIZEN_TEST_OFF, AIRTIZEN_TEST_PINK, AIRTIZEN_TEST_SINE, AIRTIZEN_TEST_SWEEP };
#define AIRTIZEN_TEST_LIMIT_S 600
/* signal: AIRTIZEN_TEST_*; hz 20..20000 (sine); channels 1..31. 0, or -1. */
int airtizen_test_signal(int signal, int hz, int channels);
/* {"signal":"off|pink|sine|sweep","hz":100,"channels":3} */
void airtizen_test_signal_json(char *out, size_t capacity);
/* The generator itself, for tests: frames of mono at 48 kHz. */
void airtizen_test_signal_render(float *out, size_t frames);
/* The speaker alignment sweep (hz unused; it ends by itself): 3 s of silence
 * for the TV's player to settle, then 30 Hz..8 kHz in 1.5 s, one slot of 2.2 s
 * per position (front left, front right, subwoofer, and with rears rear left,
 * rear right), an empty slot, and all of it once more. The phone remote
 * (remote.html, SWEEP) measures against exactly this. Renders 10 ms (480
 * frames) at frame `at`; the channel it goes to, or 0 after the end. */
int airtizen_test_sweep_render(float *out, long at, int channels);
#ifdef __cplusplus
}
#endif
#endif
