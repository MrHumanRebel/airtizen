#ifndef AIRTIZEN_MQTT_H
#define AIRTIZEN_MQTT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* MQTT client (3.1.1, QoS 0) for Home Assistant and other smart-home systems:
 * publishes what plays (retained, under <base>/...), announces itself with
 * Home Assistant MQTT discovery, and takes play/pause/next/previous on
 * <base>/command. Off by default; while off no thread runs and nothing connects. */

/* Six lines: "0|1", broker IPv4, port, user, password, base topic (empty: "airtizen"). 0, or -1. */
int airtizen_mqtt_set(const char *settings, size_t size);
/* {"ok":true,"state":"off|connecting|connected|error","broker":"a.b.c.d:1883","error":"","command":""};
 * never the password. */
void airtizen_mqtt_json(char *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
