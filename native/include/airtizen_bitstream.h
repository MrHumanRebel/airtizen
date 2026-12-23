#ifndef AIRTIZEN_BITSTREAM_H
#define AIRTIZEN_BITSTREAM_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* AirPlay music as a Dolby Digital (AC-3) or DTS bitstream for a decoder on
 * the TV's optical or HDMI output (for example a Logitech Z906). The stream
 * is carried in 48 kHz 16-bit stereo PCM as IEC 61937 bursts, so it arrives
 * intact only if the TV passes PCM through unchanged. The stereo source is
 * upmixed to 2.1 or 4.1 here; EQ and volume run before the encoder. */
/* "pcm" (default), "ac3-2.1", "ac3-4.1", "dts-2.1" or "dts-4.1". 0, or -1. */
int airtizen_bitstream_set(const char *name);
const char *airtizen_bitstream_name(void);
/* 4.1 rear delay, 0..40000 us (the right rear 3 ms more), and the LFE
 * crossover, 40..250 Hz (4th-order Linkwitz-Riley). Defaults 12 ms, 120 Hz.
 * Applied while playing. 0, or -1 when out of range. */
int airtizen_bitstream_tune(int delay_us, int crossover_hz);
void airtizen_bitstream_tuning(int *delay_us, int *crossover_hz);
/* Nonzero when a bitstream format is selected. */
int airtizen_bitstream_wanted(void);
/* One IEC 61937 burst: frames of 48 kHz stereo PCM carrying the bitstream,
 * dry (the source before EQ and volume, for the visualizer) and front (the
 * processed left/right before encoding, for the output meter), all stereo. */
typedef int (*airtizen_bitstream_sink)(const int16_t *burst, const int16_t *dry, const int16_t *front, size_t frames, void *opaque);
/* Processed and dry 16-bit PCM at 44.1 or 48 kHz, 1 or 2 channels. Bursts
 * go to sink as they complete. Returns 0, or -1 (encoder or sink failure). */
int airtizen_bitstream_process(const int16_t *pcm, const int16_t *dry, size_t frames, unsigned channels, unsigned rate, airtizen_bitstream_sink sink, void *opaque);
/* A stream ended or was flushed: the next one starts with fresh filters. */
void airtizen_bitstream_reset(void);
#ifdef __cplusplus
}
#endif
#endif
