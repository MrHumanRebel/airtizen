#ifndef AIRTIZEN_PHONE_H
#define AIRTIZEN_PHONE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Phone remote relay. The TV page owns every setting: it publishes its
 * controls (a JSON document) and the remote page, and runs the controls a
 * phone presses. Phones reach these through the LAN listener (control port
 * + 1) with the pairing token the TV shows as a QR code. */
/* 32 lowercase hex digits, or "0": no token, the LAN interface refuses everything. 0, or -1. */
int airtizen_phone_set_token(const char *token);
int airtizen_phone_token_ok(const char *value);
/* A computer signs in with the 6-digit code the TV shows: 0 and the token in
 * token_out (33 bytes); -1 wrong; -2 locked for *wait_s seconds. */
int airtizen_phone_login(const char *code, char *token_out, size_t capacity, int *wait_s);
/* The code the TV shows; empty while off. */
void airtizen_phone_code(char *out, size_t capacity);
int airtizen_phone_set_page(const char *html, size_t size);
int airtizen_phone_set_ui(const char *json, size_t size);
/* Copies (malloc, caller frees); 0 when not set. */
size_t airtizen_phone_copy_page(char **out);
size_t airtizen_phone_copy_ui(char **out);
/* The curves of a speaker measurement (JSON), from the phone for the TV page,
 * which takes them once (malloc, caller frees; 0 when there are none). */
int airtizen_phone_set_plot(const char *json, size_t size);
size_t airtizen_phone_take_plot(char **out);
/* A control the phone pressed: "<panel-id>.<index>". 0, or -1. */
int airtizen_phone_click(const char *id);
/* {"clicks":["eq-panel.0",...],"active":bool,"code":"123456","plot":bool}: the pressed controls since the last call. */
void airtizen_phone_pending(char *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
