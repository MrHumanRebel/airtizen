#ifndef AIRTIZEN_HLS_H
#define AIRTIZEN_HLS_H
#include <stddef.h>
/* AirPlay HLS video as sent by the iOS YouTube app ("mlhls" playlists).
 * The sender serves the master and media playlists only over the AirPlay
 * connection: the receiver asks for each one with an FCUP request on the
 * reverse (PTTH) channel and the sender answers with POST /action. Media
 * segments are ordinary https URLs fetched by the TV player directly.
 * The TV player reads the stored playlists from the control server at
 * /hls/<generation>/master.m3u8 and /hls/<generation>/<n>.m3u8. */
#ifdef __cplusplus
extern "C" {
#endif
#define AIRTIZEN_HLS_MAX_MEDIA 24
#define AIRTIZEN_HLS_MAX_PLAYLIST (4U * 1024U * 1024U)
/* Content-Location that must be fetched with FCUP (not http/https). */
int airtizen_hls_is_fcup_location(const char *location);
/* Starts a new session; returns 0 and queues the master request. */
int airtizen_hls_begin(const char *location, const char *session, double start_seconds);
/* Next FCUP request to send (once). Returns 1 and fills the outputs. */
int airtizen_hls_take_request(const char *session, char *url, size_t url_size, unsigned *request_id);
/* Sender reply. Returns 1 when every playlist is stored (start playback),
 * 0 when another request was queued, -1 on an invalid or unexpected reply. */
int airtizen_hls_response(const char *url, const char *data, size_t size);
void airtizen_hls_stop(void);
unsigned airtizen_hls_generation(void);
double airtizen_hls_start(void);
/* Rewritten playlist for /hls/<generation>/<name>; name is "master.m3u8" or
 * "<n>.m3u8". token (may be empty) is appended to local URLs. Returns the
 * size and a malloc'd buffer, or 0. */
size_t airtizen_hls_copy(unsigned generation, const char *name, const char *token, char **out);
/* Test hooks: pure helpers. */
char *airtizen_hls_filter_master(const char *master);
char *airtizen_hls_expand_condensed(const char *media);
#ifdef __cplusplus
}
#endif
#endif
