/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "standalone.h"
#include <string.h>

static uint32_t rd16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}
static uint32_t rd32(const uint8_t *p)
{
    return rd16(p) | rd16(p + 2) << 16;
}
static void wr16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v)
{
    wr16(p, v); wr16(p + 2, v >> 16);
}
static int fits(size_t size, uint32_t off, uint32_t n)
{
    return off <= size && n <= size - off;
}
static int power2(uint32_t n) { return n && !(n & (n - 1u)); }

int fkas_materialize_common(uint8_t *image, size_t length)
{
    if (!image || length < 52 || memcmp(image, "\177ELF\1\1\1", 7) ||
        rd16(image + 16) != 1 || rd16(image + 18) != 40 ||
        rd32(image + 20) != 1 || rd16(image + 46) != 40)
        return -1;
    const uint32_t shoff = rd32(image + 32), shnum = rd16(image + 48);
    if (!shnum || !fits(length, shoff, shnum * 40u)) return -1;
    uint8_t *bss = NULL, *symtab = NULL;
    uint32_t bss_idx = 0;
    for (uint32_t i = 1; i < shnum; ++i) {
        uint8_t *sh = image + shoff + i * 40u;
        uint32_t type = rd32(sh + 4), flags = rd32(sh + 8);
        if (type == 8 && flags == 3) {
            if (bss) return -1; /* fkas emits exactly one writable NOBITS */
            bss = sh; bss_idx = i;
        } else if (type == 2) {
            if (symtab) return -1;
            symtab = sh;
        }
    }
    if (!bss || !symtab || rd32(symtab + 36) != 16) return -1;
    uint32_t off = rd32(symtab + 16), bytes = rd32(symtab + 20);
    if (bytes % 16 || !fits(length, off, bytes)) return -1;
    uint32_t size = rd32(bss + 20), align = rd32(bss + 32);
    if (!align) align = 1;
    if (!power2(align)) return -1;
    for (uint32_t i = 0; i < bytes; i += 16) {
        uint8_t *sym = image + off + i;
        if (rd16(sym + 14) != 0xfff2u) continue;
        uint32_t a = rd32(sym + 4), n = rd32(sym + 8);
        if (!a) a = 1;
        if (!power2(a) || size > UINT32_MAX - (a - 1u)) return -1;
        uint32_t at = (size + a - 1u) & ~(a - 1u);
        if (n > UINT32_MAX - at) return -1;
        wr32(sym + 4, at);
        wr16(sym + 14, bss_idx);
        size = at + n;
        if (align < a) align = a;
    }
    wr32(bss + 20, size);
    wr32(bss + 32, align);
    return 0;
}
