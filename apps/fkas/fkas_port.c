/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Build the pinned upstream assembler with the minimal M-OS libc. */
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef FKAS_HOST
static int fkas_digit(int c) { return c >= '0' && c <= '9'; }
static int fkas_alpha(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static int fkas_alnum(int c) { return fkas_alpha(c) || fkas_digit(c); }
static int fkas_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int fkas_xdigit(int c)
{
    return fkas_digit(c) || (fkas_lower(c) >= 'a' && fkas_lower(c) <= 'f');
}
static int fkas_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

/* fkas's number() removes the sign and only calls strtoll with base 0
 * at an ASCII digit. Match the required decimal/octal/hex semantics. */
static long long fkas_strtoll(const char *s, char **end, int base)
{
    const char *p = s;
    unsigned long long v = 0;
    const unsigned long long limit = LLONG_MAX;
    if (base == 0) {
        base = 10;
        if (*p == '0') {
            base = 8;
            if ((p[1] == 'x' || p[1] == 'X') && fkas_xdigit((unsigned char)p[2])) {
                p += 2;
                base = 16;
            }
        }
    }
    for (;;) {
        int c = fkas_lower((unsigned char)*p);
        unsigned d;
        if (fkas_digit(c)) d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else break;
        if (d >= (unsigned)base) break;
        if (v > (limit - d) / (unsigned)base) v = limit;
        else v = v * (unsigned)base + d;
        ++p;
    }
    *end = (char *)p;
    return (long long)v;
}
#define isdigit fkas_digit
#define isalpha fkas_alpha
#define isalnum fkas_alnum
#define tolower fkas_lower
#define isxdigit fkas_xdigit
#define isspace fkas_space
#define strtoll fkas_strtoll
#endif

/* The original assembler assumes successful growth in several places.
 * Fail through the application runtime, rather than dereferencing NULL. */
static void *fkas_checked_realloc(void *p, size_t size)
{
    void *q = realloc(p, size ? size : 1u);
    if (!q) {
        puts("fkas: out of memory");
        exit(1);
    }
    return q;
}
#define realloc fkas_checked_realloc
#include "fkas_static.c"
#undef realloc
