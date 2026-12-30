# fkas for M-OS 2

This is a separate GPL-3.0-or-later command-line application around the
original FRANK Dev Thumb-1 assembler. It is not linked into the firmware.
The assembler is pinned to FRANK Dev v1.00, commit
`ab53dbd596049701e0a99f84ee65feaacbfca550`. CMake downloads only `fkas.c` and `fkas.h` into the build directory and checks
their SHA-256 digests. The upstream GPL license is included here. The equivalent offline build accepts a checkout of that exact
revision via `-DFKAS_FRANK_DEV_DIR=<path>` (LF line endings). Keep these upstream
sources, the license and this wrapper available when distributing the binary.

M-OS gives 4 KB of stack to an application, so CMake makes a copy of `fkas.c`
(`frank-upstream/fkas_static.c` in the build directory), in which the state of
the assembler and the line buffer are static. Nothing else is changed there.

## Build

The same Pico SDK and toolchain as for the other applications (see `apps/tcc`):

```
cmake -S apps/fkas -B build-fkas -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build-fkas
```

Output: `apps/compiled/bin/fkas`, copy it to `/mos2/bin` of the SD card.
Host build (no Pico SDK): add `-DFKAS_HOST=ON` in a separate build directory.

## Usage

```
fkas [--standalone] [-o output] input.s
```

The default output is `a.o` (`a.elf` for `--standalone`) in the current
directory. The whole text and the object are in RAM: about 70 KB of the heap is
required for a text of 4 KB and 190 KB for a text of 64 KB, the application
itself is included.

fkas is not a general assembler: it accepts the instructions, directives and
"divided" syntax, which `cc1` of GCC 2.95.3 (thumb) writes. The output of modern GCC
(`.cpu`, `.syntax unified`, `movs`...) is not accepted.

The output is ELF ET_REL, that is the format of M-OS applications. A file with
a global `main` and without external symbols can be started at once,
see [examples/hello.s](examples/hello.s):

```
fkas --standalone hello.s -o hello
hello
```

`--standalone` places COMMON symbols (`.comm`) into `.bss` of the object,
because the M-OS loader does not allocate them. Without this switch fkas keeps
the original relocatable object.

## Several files

Objects are linked together by `tcc`, C files can be added:

```
fkas main.s -o main.o
fkas --standalone data.s -o data.o
tcc -nostdlib -c show.c -o show.o
tcc -nostdlib -r main.o data.o show.o -o prog
```

`tcc -r` does not allocate COMMON symbols also, so `--standalone` is required for
a file with `.comm`. Such a symbol should be only in one of the files.
Put `-lmos` at the end to add functions of `libs/runtime`. It has no helpers
of GCC 2.95 (`__gccmain`, `__divsi3`, `__udivsi3`, `__modsi3`...), a program,
that calls them, should supply them itself: the M-OS loader rejects undefined symbols.
