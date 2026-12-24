#ifndef AIRTIZEN_RUNTIME_H
#define AIRTIZEN_RUNTIME_H

#ifdef __cplusplus
extern "C" {
#endif

int airtizen_runtime_start(const char *device_name);
void airtizen_runtime_stop(void);
/* Changes only discovery/negotiation metadata; restarts an active receiver. */
int airtizen_runtime_set_discovery_profile(const char *profile);
const char *airtizen_runtime_status_json(void);
const char *airtizen_runtime_status_lite_json(void);
/* Compact status for change notification; NULL when busy (never blocks). */
const char *airtizen_runtime_status_notify_json(void);
/* Renames the receiver (restarting discovery and AirPlay if running). */
int airtizen_runtime_rename(const char *name);
void airtizen_runtime_set_logging(int on);
int airtizen_runtime_set_dlna(int on);

#ifdef __cplusplus
}
#endif

#endif
