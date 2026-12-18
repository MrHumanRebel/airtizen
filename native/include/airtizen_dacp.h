#ifndef AIRTIZEN_DACP_H
#define AIRTIZEN_DACP_H
#include <stddef.h>
/* DACP remote control: the TV remote drives the sender's playback.
 * The sender announces DACP-ID and Active-Remote in its RTSP SETUP and
 * advertises iTunes_Ctrl_<DACP-ID>._dacp._tcp over mDNS. Commands are
 * "GET /ctrl-int/1/<command>" to that service with the Active-Remote header. */
#ifdef __cplusplus
extern "C" {
#endif
/* remote: the sender's IPv4 (4 bytes) or IPv4-mapped IPv6 (16 bytes) address. */
void airtizen_dacp_session(const char *dacp_id, const char *active_remote, const unsigned char *remote, int remote_length);
void airtizen_dacp_clear(void);
int airtizen_dacp_available(void);
/* playpause, nextitem, previtem, pause, play. Returns 0 when queued. */
int airtizen_dacp_command(const char *command);
/* mDNS response packet (from the discovery socket). */
void airtizen_dacp_mdns_response(const unsigned char *packet, size_t size);
/* Test hook: the sender's DACP port is already known. */
void airtizen_dacp_found(const char *dacp_id, unsigned short port);
/* Commands sent successfully (diagnostics/tests). */
unsigned airtizen_dacp_sent(void);
#ifdef __cplusplus
}
#endif
#endif
