/* Sign-in codes: 6 digits per token, wrong codes lock for 30 s, 20 replace the code. */
#include "../native/include/airtizen_phone.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
extern time_t airtizen_phone_test_clock;
static int login(const char *code, char *token) { int wait; return airtizen_phone_login(code, token, 33, &wait); }
int main(void) {
    static const char *T = "0123456789abcdef0123456789abcdef";
    char code[7], first[7], wrong[7], token[33]; int i, wait, seen = 0;
    airtizen_phone_code(code, sizeof(code)); assert(!code[0]); /* off: no code */
    assert(login("000000", token) == -1);
    assert(!airtizen_phone_set_token(T)); airtizen_phone_code(first, sizeof(first));
    assert(strlen(first) == 6 && strspn(first, "0123456789") == 6);
    assert(!login(first, token) && !strcmp(token, T));
    assert(login("12345", token) == -1 && login("12a456", token) == -1);
    snprintf(wrong, sizeof(wrong), "%06d", (atoi(first) + 1) % 1000000);
    /* Each restart (the TV sets its token again) has a new code. */
    for (i = 0; i < 20; ++i) { assert(!airtizen_phone_set_token(T)); airtizen_phone_code(code, sizeof(code)); seen += strcmp(code, first) != 0; }
    assert(seen >= 19);
    snprintf(wrong, sizeof(wrong), "%06d", (atoi(code) + 1) % 1000000);
    /* 5 wrong: locked for 30 s, the right code too; then open again. */
    for (i = 0; i < 4; ++i) assert(login(wrong, token) == -1);
    assert(airtizen_phone_login(wrong, token, 33, &wait) == -2 && wait == 30);
    assert(airtizen_phone_login(code, token, 33, &wait) == -2 && wait == 30);
    airtizen_phone_test_clock += 31;
    assert(!login(code, token)); /* the right code resets the count */
    /* 20 wrong in a row: the code is replaced; the old one no longer works. */
    for (i = 0; i < 20; ++i) { if (login(wrong, token) == -2) { --i; airtizen_phone_test_clock += 31; } }
    airtizen_phone_code(first, sizeof(first));
    assert(strcmp(first, code) && login(code, token) == -1 && !login(first, token));
    /* Off: no code, no sign-in. */
    assert(!airtizen_phone_set_token("0")); airtizen_phone_code(code, sizeof(code)); assert(!code[0] && login(first, token) == -1);
    puts("phone sign-in codes ok");
    return 0;
}
