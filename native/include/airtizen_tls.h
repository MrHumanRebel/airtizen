#ifndef AIRTIZEN_TLS_H
#define AIRTIZEN_TLS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* HTTPS for the phone remote. A local CA (made on the TV, kept by the TV page)
 * signs the TV's certificate for its LAN address. The front listens on the
 * public port: TLS goes on to the plain HTTP interface on 127.0.0.1:backend;
 * plain HTTP is sent on to https://, except /ca.crt, the CA to install once on
 * the phone. Nothing runs until an identity is set. */

/* The CA as kept by the page: its PEM key and PEM certificate. Empty or not
 * usable: a new CA is made. Returns the bundle to keep (malloc'd), or NULL
 * when the TV has no randomness or the certificate cannot be made. */
char *airtizen_tls_identity(const char *bundle, size_t size);
/* Starts the front once an identity is set; again: a new certificate if the
 * TV's address changed. 0, or -1. */
int airtizen_tls_start(unsigned short port, unsigned short backend);
void airtizen_tls_stop(void);
int airtizen_tls_running(void);
#ifdef __cplusplus
}
#endif
#endif
