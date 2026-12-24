#ifndef AIRTIZEN_NACL_AUDIO_QUEUE_H
#define AIRTIZEN_NACL_AUDIO_QUEUE_H
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AIRTIZEN_AUDIO_FRAMES 16384
#define AIRTIZEN_AUDIO_TAP 1024
#define AIRTIZEN_LEVEL_BANDS 32
/* One producer/one callback, bounded PCM queue. PPAPI output is always stereo. */
typedef struct {
    pthread_mutex_t mutex;
    int16_t samples[AIRTIZEN_AUDIO_FRAMES * 2];
    size_t read_frame, count;
    unsigned channels;
    int open;
    uint64_t rendered_frames, underruns; /* underruns: gaps shorter than 0.5 s (a pause is not one) */
    size_t starved; /* silent frames rendered since the queue ran dry */
    int16_t dry[AIRTIZEN_AUDIO_FRAMES]; /* queued frames before EQ and volume, mono */
    int16_t tap[AIRTIZEN_AUDIO_TAP]; /* dry copy of the last played frames, for the visualizer */
    size_t tap_pos;
    int out_peak[2]; /* output meter: what the TV plays, since the last read */
    double out_square_lr[2];
    size_t out_frames;
    int meter_fed; /* a bitstream plays: the meter measures what was encoded, not the bursts */
} airtizen_audio_queue;
void airtizen_audio_queue_init(airtizen_audio_queue *queue);
void airtizen_audio_queue_destroy(airtizen_audio_queue *queue);
void airtizen_audio_queue_open(airtizen_audio_queue *queue, unsigned channels);
void airtizen_audio_queue_close(airtizen_audio_queue *queue);
int airtizen_audio_queue_write(airtizen_audio_queue *queue, const void *pcm, size_t bytes);
/* As write; dry holds the same frames before EQ and volume (the visualizer's source). */
int airtizen_audio_queue_write_dry(airtizen_audio_queue *queue, const void *pcm, const void *dry, size_t bytes);
void airtizen_audio_queue_render(airtizen_audio_queue *queue, void *stereo, size_t bytes);
/* 32 log-spaced band levels (0..63) of what was just played; returns 0 when silent. */
int airtizen_audio_queue_levels(airtizen_audio_queue *queue, unsigned rate, uint8_t *levels);
/* Output meter since the last call, in tenths of dBFS (-999 = silence): left
 * and right sample peak and the RMS of both. Returns the frames measured. */
/* rms_tenths: both channels, left, right. */
size_t airtizen_audio_queue_meter(airtizen_audio_queue *queue, int peak_tenths[2], int rms_tenths[3]);
/* Meter input while the output carries a bitstream (stereo frames); NULL
 * returns the meter to the rendered output. */
void airtizen_audio_queue_meter_feed(airtizen_audio_queue *queue, const int16_t *stereo, size_t frames);
/* Replaces the visualizer tap with AIRTIZEN_AUDIO_TAP mono frames played elsewhere. */
void airtizen_audio_queue_tap_set(airtizen_audio_queue *queue, const int16_t *mono);
#ifdef __cplusplus
}
#endif
#endif
