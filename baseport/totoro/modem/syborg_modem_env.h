/* SPDX-License-Identifier: MIT */
/* totoro (Samsung GT-S5360, symbian-s5360): what qembian's shared modem core
 * (src/qemu-syborg/hw/arm/syborg_modem_core.c) needs, inside the EKA2 kernel
 * (GCCE 4.4, no C library). Same role as qembian's hosted-board
 * src/hosted/include/board/syborg_modem_env.h. va_list comes from gcce.h. */
#ifndef SYBORG_MODEM_ENV_H
#define SYBORG_MODEM_ENV_H

typedef unsigned char uint8_t;
typedef signed char int8_t;
typedef unsigned short uint16_t;
typedef short int16_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef unsigned long long uint64_t;
typedef long long int64_t;
typedef __SIZE_TYPE__ size_t;
#ifndef __cplusplus
typedef _Bool bool;
#define true 1
#define false 0
#endif
#ifndef NULL
#define NULL 0
#endif

#ifdef __cplusplus
extern "C" {
#endif
void *memcpy(void *d, const void *s, size_t n);     /* ekern exports */
void *memset(void *d, int c, size_t n);
int totoro_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);   /* modem_env.c */
void *totoro_modem_alloc_zero(size_t n);           /* totoro_modem.cpp: Kern::AllocZ */
#ifdef __cplusplus
}
#endif
#define vsnprintf totoro_vsnprintf
#define SYBMODEM_ALLOC_ZERO(n) totoro_modem_alloc_zero(n)

static inline int sybmodem_memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (; n; n--, x++, y++) {
        if (*x != *y) {
            return *x - *y;
        }
    }
    return 0;
}

static inline size_t sybmodem_strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static inline char *sybmodem_strchr(const char *s, int c)
{
    for (; *s; s++) {
        if (*s == (char)c) {
            return (char *)s;
        }
    }
    return c ? NULL : (char *)s;
}

static inline int sybmodem_strncmp(const char *a, const char *b, size_t n)
{
    for (; n && *a && *a == *b; n--, a++, b++) {
    }
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}

static inline char *sybmodem_strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}
#define memcmp sybmodem_memcmp
#define strlen sybmodem_strlen
#define strchr sybmodem_strchr
#define strncmp sybmodem_strncmp
#define strcpy sybmodem_strcpy
#endif
