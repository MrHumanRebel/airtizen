#ifndef AIRTIZEN_CORE_H
#define AIRTIZEN_CORE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int running, connected, paired;
    uint32_t sample_rate;
    uint64_t audio_bytes, video_frames;
    char device[128], audio[32], codec[16], last_error[128];
    float volume_db;          /* sender volume, -144 (mute) .. 0 */
    unsigned volume_version;  /* increments on every sender volume change */
    unsigned long audio_overflows; /* packets dropped: the output queue was full */
    int bitstream; /* music goes out as AC-3/DTS (airtizen_bitstream) */
    unsigned long audio_underruns; /* output ran dry for under 0.5 s (NaCl only) */
    unsigned long audio_lost;      /* RTP packets never received, played as silence */
} airtizen_core_state;
int airtizen_core_start(const char *device_name);
void airtizen_core_stop(void);
void airtizen_core_snapshot(airtizen_core_state *out);
/* Developer mode: keep the recent-log ring; off, nothing is logged. Call
 * where airtizen_core_start/stop are serialized (the runtime lock). */
void airtizen_core_set_logging(int on);
/* JSON array of bounded recent logs. Caller owns the supplied buffer. */
void airtizen_core_logs_json(char *out, size_t capacity);
/* 16-bit PCM from another source (Snapcast) through EQ, DSP and the output,
 * as AirPlay audio; gain 0..1 replaces the sender volume. -1 while an AirPlay
 * sender is connected (it keeps the output). */
int airtizen_core_feed(const int16_t *pcm, size_t frames, int channels, int rate, float gain, const char *name, const char *codec);
/* A test signal (airtizen_testsignal): 48 kHz stereo, no EQ, loudness or
 * volume; channels as airtizen_test_signal. -1 while AirPlay has the output. */
int airtizen_core_feed_test(const int16_t *pcm, size_t frames, int channels);
/* The other source stopped: output idle, unless AirPlay has it. */
void airtizen_core_feed_end(void);
/* Append an already redacted operational diagnostic to the bounded log. */
void airtizen_core_note(const char *message);
/* Track change. Gapless: a FLUSH lets queued audio play out and keeps the
 * bitstream encoder running. Fade: as Gapless, the old track's last 2 s fade
 * out and the next fades in over 1 s. */
enum { AIRTIZEN_TRANSITION_OFF, AIRTIZEN_TRANSITION_GAPLESS, AIRTIZEN_TRANSITION_FADE };
void airtizen_core_set_transition(int mode);
int airtizen_core_transition(void);
#ifdef __cplusplus
}
#endif
#endif
