#ifndef AIRTIZEN_WLED_H
#define AIRTIZEN_WLED_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Colours of the playing album on a WLED light (found by mDNS, _wled._tcp),
 * sent as WLED realtime UDP (DNRGB, port 21324). WLED returns to its own
 * effect 2 s after the last frame. Nothing is sent to the network before the
 * first airtizen_wled_set with search or on. */
#define AIRTIZEN_WLED_COLORS 6
/* As airtizen_govee_set: "mode,brightness,light[,rrggbb...]". 0, or -1. */
int airtizen_wled_set(const char *csv);
/* {"ok":true,"state":"idle|searching|none|ready|showing|off","lights":n,"light":i,"model":"<name>","leds":n} */
void airtizen_wled_json(char *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
