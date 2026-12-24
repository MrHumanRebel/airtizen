#ifndef AIRTIZEN_SNAPCAST_H
#define AIRTIZEN_SNAPCAST_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Snapcast client: synchronized multiroom audio from a snapserver (FLAC or
 * PCM, 16-bit), played through EQ, DSP and the output as AirPlay audio is.
 * The server's volume, mute and client latency apply, so Home Assistant's
 * Snapcast integration controls this TV like any snapclient. AirPlay senders
 * keep priority. Nothing is sent before the first airtizen_snapcast_set on. */
/* "0" off; "1" on, server found by mDNS (_snapcast._tcp); "1,a.b.c.d[:port]". 0, or -1. */
int airtizen_snapcast_set(const char *csv);
/* {"ok":true,"state":"off|searching|none|connecting|ready|playing|error","server":"a.b.c.d:1704",
 *  "codec":"flac","rate":48000,"volume":100,"muted":false,"error":"..."} */
void airtizen_snapcast_json(char *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
