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
/* Parses "e,p,g0,...,g31[,match,loudness[,boost]]" (integers). Returns 0 on success.
 * match: the EQ curve's loudness change is compensated (equal loudness
 * in and out). loudness: tracks are normalized to one level before the EQ.
 * boost: 0..120 tenths of a dB added before the limiter.
 * Trailing fields that are left out are off. */
int airtizen_eq_set_csv(const char *csv);
/* Parametric mode: "mode,n,(type,hz,gain,q) * n", integers.
 * mode 0: the 32-band graphic EQ above; mode 1: these n (0..32) filters in
 * order, in place of the bands. type: 0 peak, 1 low shelf, 2 high shelf,
 * 3 low pass, 4 high pass (RBJ cookbook). hz 10..22000, gain in tenths of a
 * dB -240..120 (peak and shelves), q in hundredths 10..2000 (0.1..20; for a
 * shelf its slope Q). Returns 0, or -1 for anything outside these ranges. */
#define AIRTIZEN_EQ_POINTS 32
int airtizen_eq_set_peq(const char *csv);
/* Level options; see airtizen_eq_set_csv. */
void airtizen_eq_set_level(int match, int loudness);
/* A new track starts: its loudness is measured afresh. */
void airtizen_eq_new_track(void);
/* Current normalization gain in dB (0 when off), for diagnostics. */
double airtizen_eq_loudness_gain_db(void);
double airtizen_eq_center_hz(unsigned band);
int airtizen_eq_active(void);
/* In-place processing of interleaved 16-bit PCM; volume is linear gain. */
void airtizen_eq_process(int16_t *samples, size_t frames, unsigned channels, unsigned rate, float volume);
void airtizen_eq_reset(void);
#ifdef __cplusplus
}
#endif
#endif
