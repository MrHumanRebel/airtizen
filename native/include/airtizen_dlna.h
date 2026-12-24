#ifndef AIRTIZEN_DLNA_H
#define AIRTIZEN_DLNA_H
#include <netinet/in.h>
#ifdef __cplusplus
extern "C" {
#endif
/* UPnP / DLNA MediaRenderer for Android and Windows senders (BubbleUPnP,
 * Windows "Cast to Device"). SSDP on 239.255.255.250:1900; description, SOAP
 * control and eventing over HTTP on port 49152 (or the next free one).
 * AVTransport plays the sent URL with the shared-media player
 * (airtizen_playback), as AirPlay video does. Sent images are not shown. */
int airtizen_dlna_start(struct in_addr address);
void airtizen_dlna_stop(void);
/* The HTTP port in use, 0 when not running. */
int airtizen_dlna_port(void);
#ifdef __cplusplus
}
#endif
#endif
