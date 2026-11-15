/* Host test of baseport/totoro/modem/modem_env.c (totoro_vsnprintf) against the
 * C library's snprintf, for the formats qembian's modem core uses.
 * Build: tests/test_modem_env.py */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define __SIZE_TYPE__ unsigned long
#include "syborg_modem_env.h"

static int fmt(char *b, size_t n, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int r = totoro_vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}

#define CHECK(n, f, ...) do { char a[64], b[64]; int ra = fmt(a, n, f, __VA_ARGS__); \
    int rb = snprintf(b, n, f, __VA_ARGS__); \
    if (ra != rb || strcmp(a, b)) { printf("FAIL %s: [%s]%d vs [%s]%d\n", f, a, ra, b, rb); fails++; } } while (0)

int main(void)
{
    int fails = 0;
    CHECK(64, "%02x %02x %04x", 5u, 0xabu, 0x1fu);
    CHECK(64, "ch %u len %u: %x", 3u, 2048u, 0xdeadbeefu);
    CHECK(64, "%d %d %d", 0, -42, 2147483647);
    CHECK(64, "port %u bad read 0x%x\n", 1u, 0x1ffcu);
    CHECK(64, "[%s] %%", "abc");
    CHECK(8, "%s", "truncated text");
    CHECK(64, "%5d|%05d", -12, -12);
    CHECK(1, "%u", 123u);
    printf(fails ? "%d failures\n" : "ok\n", fails);
    return fails != 0;
}
