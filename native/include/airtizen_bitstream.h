#ifndef AIRTIZEN_BITSTREAM_H
#define AIRTIZEN_BITSTREAM_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* AirPlay music as Dolby Digital (AC-3) or DTS for a decoder on the TV's
 * optical or HDMI output (for example a Logitech Z906). The stream goes to
 * the TV's own media player as fragmented MP4 (the page plays it through
 * Media Source Extensions), which passes it on as a bitstream when the TV's
 * Digital Output Audio Format is Dolby Digital, DTS or Auto. The stereo
 * source is upmixed to 2.1 or 4.1 here; EQ and volume run before the encoder. */
/* "pcm" (default), "ac3-2.1", "ac3-4.1", "dts-2.1" or "dts-4.1". 0, or -1. */
int airtizen_bitstream_set(const char *name);
const char *airtizen_bitstream_name(void);
/* 4.1 rear delay, 0..40000 us (the right rear 3 ms more), and the LFE
 * crossover, 60..120 Hz. Defaults 12 ms, 120 Hz.
 * Applied while playing. 0, or -1 when out of range. */
int airtizen_bitstream_tune(int delay_us, int crossover_hz);
/* Dolby Digital packing: 0 'ac-3', 1 AC-3 in 'mp4a', 2 E-AC-3. 0, or -1. */
int airtizen_bitstream_variant(int variant);
void airtizen_bitstream_tuning(int *delay_us, int *crossover_hz);
/* Time alignment, for speakers at different distances: the fronts and the
 * subwoofer each delayed 0..20000 us; the rears play the rear delay after
 * the fronts (front + rear). flags: 1 rear polarity inverted, 2 subwoofer
 * polarity inverted. Defaults 0. Applied while playing. 0, or -1. */
int airtizen_bitstream_align(int front_us, int sub_us, int flags);
/* Speaker levels in tenths of a dB, -120..60 each, on top of the volume,
 * which moves them all: front pair, rear pair, subwoofer. Defaults 0. Fronts
 * above 0 lower the others instead. Applied while playing. 0, or -1. */
int airtizen_bitstream_levels(int front, int rear, int sub);
void airtizen_bitstream_get_levels(int levels[3]);
/* Linkwitz-Riley crossover slope, 12, 24 (default) or 48 dB per octave.
 * Applied while playing. 0, or -1. */
int airtizen_bitstream_set_slope(int slope);
int airtizen_bitstream_slope(void);
/* Audio thread, before each process call: 0 the normal upmix; else a test
 * signal (the left input) only to these channels (1 FL, 2 FR, 4 LFE, 8 RL,
 * 16 RR), through the crossover, alignment, polarity and levels music gets. */
void airtizen_bitstream_route(int channels);
void airtizen_bitstream_alignment(int *front_us, int *sub_us, int *flags);
/* Nonzero when a bitstream format is selected. */
int airtizen_bitstream_wanted(void);
/* Per encoded frame, 48 kHz stereo: dry (the source before EQ and volume,
 * for the visualizer) and front (the processed left/right before encoding,
 * for the output meter). */
typedef int (*airtizen_bitstream_sink)(const int16_t *dry, const int16_t *front, size_t frames, void *opaque);
/* Processed and dry 16-bit PCM at 44.1 or 48 kHz, 1 or 2 channels. Encoded
 * frames go to the stream. Returns 0, or -1 (encoder or sink failure). */
int airtizen_bitstream_process(const int16_t *pcm, const int16_t *dry, size_t frames, unsigned channels, unsigned rate, airtizen_bitstream_sink sink, void *opaque);
/* A stream ended or was flushed: the next one starts with fresh filters. */
void airtizen_bitstream_reset(void);
/* The current stream: nonzero once it has an init segment and a fragment.
 * Fragments start..latest are kept; a new generation is a new stream. codec
 * is "ac3" (sample entry ac-3) or "dts" (mp4a, object type 0xA9). */
int airtizen_bitstream_stream(unsigned *generation, unsigned long long *start, unsigned long long *latest, char *codec, size_t codec_size);
/* A copy of the init segment (init nonzero) or fragment seq for the caller to
 * free(), and the generation it belongs to. Returns its size, or 0. */
size_t airtizen_bitstream_copy(int init, unsigned long long seq, uint8_t **data, unsigned *generation);
/* The page's media player is at position_ms of stream generation. */
void airtizen_bitstream_position(unsigned generation, long long position_ms);
/* What plays now, by the last position report (at most 0.5 s old): the last
 * frames of dry mono (the visualizer) and the processed stereo played since
 * the previous call, up to front_max frames (the output meter). Returns
 * frames, or 0 when nothing plays. */
size_t airtizen_bitstream_tap(int16_t *dry, size_t frames, int16_t *front, size_t front_max, size_t *front_frames);
#ifdef __cplusplus
}
#endif
#endif
