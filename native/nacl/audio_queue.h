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
#define AIRTIZEN_AUDIO_CUSHION 1100 /* ~25 ms left after each callback */
#define AIRTIZEN_AUDIO_WINDOW 44100 /* frames rendered between latency decisions */
/* One producer/one callback, bounded PCM queue. PPAPI output is always stereo. */
typedef struct {
    pthread_mutex_t mutex;
    int16_t samples[AIRTIZEN_AUDIO_FRAMES * 2];
    size_t read_frame, count;
    unsigned channels;
    int open;
    uint64_t rendered_frames, underruns;
    int16_t dry[AIRTIZEN_AUDIO_FRAMES]; /* queued frames before EQ and volume, mono */
    int16_t tap[AIRTIZEN_AUDIO_TAP]; /* dry copy of the last played frames, for the visualizer */
    size_t tap_pos;
    /* Adaptive latency: the lowest depth left after a callback over about a
     * second is cushion nobody needed; it is played out slightly fast. */
    size_t low, window, target, trim;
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
#ifdef __cplusplus
}
#endif
#endif
