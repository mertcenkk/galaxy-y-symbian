/* SPDX-License-Identifier: MIT */
/* totoro: a small vsnprintf for qembian's modem core (formats it uses: %d %u %x
 * %s %c %%, with 0-padding and a width, and the l/z length flags ignored). */
#include "syborg_modem_env.h"

static void put(char *buf, size_t n, size_t *o, char c)
{
    if (*o + 1 < n) {
        buf[*o] = c;
    }
    (*o)++;
}

int totoro_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    size_t o = 0;
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put(buf, n, &o, *fmt);
            continue;
        }
        fmt++;
        char pad = ' ';
        int width = 0;
        if (*fmt == '-') {
            fmt++;                       /* left alignment: not used by the core, ignored */
        }
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h') {
            fmt++;
        }
        char tmp[12];
        int len = 0, neg = 0;
        unsigned v = 0, base = 10;
        switch (*fmt) {
        case 'd': {
            int d = va_arg(ap, int);
            neg = d < 0;
            v = neg ? 0u - (unsigned)d : (unsigned)d;
            break;
        }
        case 'u':
            v = va_arg(ap, unsigned);
            break;
        case 'x':
        case 'X':
            v = va_arg(ap, unsigned);
            base = 16;
            break;
        case 'c':
            put(buf, n, &o, (char)va_arg(ap, int));
            continue;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) {
                s = "(null)";
            }
            for (int w = (int)sybmodem_strlen(s); w < width; w++) {
                put(buf, n, &o, ' ');
            }
            while (*s) {
                put(buf, n, &o, *s++);
            }
            continue;
        }
        case 0:
            fmt--;
            continue;
        default:                         /* "%%" and anything unknown: the character itself */
            put(buf, n, &o, *fmt);
            continue;
        }
        do {
            unsigned dgt = base == 16 ? (v & 15) : v % 10;
            tmp[len++] = (char)(dgt < 10 ? '0' + dgt : 'a' + dgt - 10);
            v = base == 16 ? v >> 4 : v / 10;
        } while (v && len < (int)sizeof(tmp));
        if (neg && pad == '0') {
            put(buf, n, &o, '-');
        }
        for (int w = len + neg; w < width; w++) {
            put(buf, n, &o, pad);
        }
        if (neg && pad != '0') {
            put(buf, n, &o, '-');
        }
        while (len) {
            put(buf, n, &o, tmp[--len]);
        }
    }
    if (n) {
        buf[o < n ? o : n - 1] = 0;
    }
    return (int)o;
}
