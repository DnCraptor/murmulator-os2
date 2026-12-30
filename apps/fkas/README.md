# fkas for native DOS

This is a separate GPL-3.0-or-later command-line application around the
original FRANK Dev Thumb-1 assembler. It is not linked into the MIT firmware.
The assembler is pinned to FRANK Dev v1.00, commit
`ab53dbd596049701e0a99f84ee65feaacbfca550`. CMake downloads only `fkas.c` and `fkas.h` into the build directory and checks
their SHA-256 digests. The upstream GPL license is included here. The equivalent offline build accepts a checkout of that exact
revision via `-DFKAS_FRANK_DEV_DIR=<path>` (LF line endings). Keep these upstream
sources, the license and this wrapper available when distributing the binary.

Native DOS build, with the same Pico SDK/toolchain as elf2ez:

```
cmake -S apps/fkas -B build-fkas -DCMAKE_BUILD_TYPE=Release
cmake --build build-fkas
```

Output: `apps/compiled/fkas.com`.
Host build (no Pico SDK): add `-DFKAS_HOST=ON` in a separate build directory.

The compiler proper emits assembly, not an ELF, even with a `.elf` extension.
For a single translation unit with a global `main`, using the FRANK runtime:

```
cc1.exe -O2 breakout.i -o breakout.s
fkas --standalone breakout.s -o breakout.elf
elf2ez breakout.elf
breakout.exe
```

The cc1 input must be preprocessed first when it uses includes/macros.
`--standalone` materializes tentative COMMON definitions in the object's
existing .bss, because the murm386 loaders do not allocate SHN_COMMON symbols.
Without that switch fkas preserves the original relocatable object, suitable
for a later multi-object link. Multi-file linking and the full GCC 2.95 helper
ABI are separate tasks; the firmware patch supplies only the C __gccmain hook.
