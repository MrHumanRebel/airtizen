#ifndef AIRTIZEN_EQ_H
#define AIRTIZEN_EQ_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 32-band graphic equalizer for the decoded PCM path.
 * Flat or disabled settings are bit-exact: samples only receive the sender
 * volume exactly as before. Active settings run in double precision with
 * TPDF dither back to 16-bit. */
#define AIRTIZEN_EQ_BANDS 32
#define AIRTIZEN_EQ_MAX_DB 12.0
/* Gains and preamp are tenths of a dB, clamped to +/-120 (preamp -240..120). */
int airtizen_eq_set(int enabled, int preamp_tenths, const int gains_tenths[AIRTIZEN_EQ_BANDS]);
/* Parses "e,p,g0,...,g31" (integers). Returns 0 on success. */
int airtizen_eq_set_csv(const char *csv);
double airtizen_eq_center_hz(unsigned band);
int airtizen_eq_active(void);
/* In-place processing of interleaved 16-bit PCM; volume is linear gain. */
void airtizen_eq_process(int16_t *samples, size_t frames, unsigned channels, unsigned rate, float volume);
void airtizen_eq_reset(void);
#ifdef __cplusplus
}
#endif
#endif
