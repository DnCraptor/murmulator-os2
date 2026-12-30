/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fkas.h"
#include "standalone.h"

#ifndef FKAS_HOST
#include "native_process.h"
#include "dos_api_version.h"
/* The upstream assembler keeps a 1024-entry hash table on the stack. */
#define FKAS_STACK_SIZE (32u * 1024u)
static native_dos_process_requirements requirements = {
    .struct_size = sizeof(native_dos_process_requirements),
    .native_stack_size = FKAS_STACK_SIZE,
};
native_dos_process_requirements *__native_dos_process_requirements(void)
{
    return &requirements;
}
#endif

static int same_path(const char *a, const char *b)
{
    for (;;) {
        unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static char *read_source(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    char *s = NULL;
    if (fseek(f, 0, SEEK_END) != 0) goto done;
    long end = ftell(f);
    if (end < 0 || (uint64_t)end >= UINT32_MAX || (uint64_t)end >= SIZE_MAX ||
        fseek(f, 0, SEEK_SET) != 0) goto done;
    size_t n = (size_t)end;
    s = malloc(n + 1);
    if (!s) goto done;
    if (fread(s, 1, n, f) != n || memchr(s, 0, n)) {
        free(s); s = NULL; goto done;
    }
    /* DOS editors and cc1 may use CRLF; upstream fkas expects LF. */
    size_t w = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\r') {
            if (i + 1 < n && s[i + 1] == '\n') continue;
            s[w++] = '\n';
        } else s[w++] = s[i];
    }
    s[w] = 0;
done:
    fclose(f);
    return s;
}

static int usage(void)
{
    puts("Usage: fkas [--standalone] [-o output] input.s");
    puts("  Default output: a.o (ARM ELF32 ET_REL)");
    puts("  --standalone: allocate COMMON in .bss for single-file execution");
    return 1;
}

int main(int argc, char **argv)
{
    const char *in = NULL, *out = NULL;
    int standalone = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(); return 0;
        } else if (!strcmp(argv[i], "--standalone")) standalone = 1;
        else if (!strcmp(argv[i], "-o") && i + 1 < argc && !out) out = argv[++i];
        else if (argv[i][0] != '-' && !in) in = argv[i];
        else return usage();
    }
    if (!in) return usage();
    if (!out) out = standalone ? "a.elf" : "a.o";
    if (same_path(in, out)) { puts("fkas: input and output must differ"); return 1; }
#ifndef FKAS_HOST
    dos_malloc_set_policy(DOS_MALLOC_POLICY_MESSAGE_EXIT);
#endif
    char *src = read_source(in);
    if (!src) { printf("fkas: cannot read assembly: %s\n", in); return 1; }
    uint8_t *obj = NULL;
    uint32_t bytes = 0;
    char *errors = NULL;
    int rc = fkas_assemble(src, in, &obj, &bytes, &errors);
    free(src);
    if (rc || !obj) {
        puts(errors ? errors : "fkas: assembly failed");
        free(errors); free(obj); return 1;
    }
    free(errors);
    if (standalone && fkas_materialize_common(obj, bytes)) {
        puts("fkas: invalid standalone ELF/COMMON layout");
        free(obj); return 1;
    }
    FILE *f = fopen(out, "wb");
    if (!f) { printf("fkas: cannot create %s\n", out); free(obj); return 1; }
    int failed = fwrite(obj, 1, bytes, f) != bytes;
    if (fclose(f) != 0) failed = 1;
    free(obj);
    if (failed) {
        remove(out);
        printf("fkas: cannot write %s\n", out);
        return 1;
    }
    printf("fkas: %s (%lu bytes)\n", out, (unsigned long)bytes);
    return 0;
}
