#ifndef AIRTIZEN_GOVEE_H
#define AIRTIZEN_GOVEE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Colours of the playing album on a Govee light, over Govee's LAN API (UDP on
 * the local network, "LAN Control" switched on in the Govee app). Nothing is
 * sent to the network before the first airtizen_govee_set with search or on. */
#define AIRTIZEN_GOVEE_COLORS 6
/* "mode,brightness,light[,rrggbb...]": mode 0 idle, 1 look for lights only,
 * 2 show the colours; brightness 5..100 percent; light is the index in the
 * list of lights found. Returns 0, or -1 for malformed input. */
int airtizen_govee_set(const char *csv);
/* {"ok":true,"state":"idle|searching|none|ready|showing|off","lights":n,"light":i,"model":"H619A"}
 * off: the light is switched off; it is never switched on from here. */
void airtizen_govee_json(char *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
