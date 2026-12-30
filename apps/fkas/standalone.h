/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FKAS_STANDALONE_H
#define FKAS_STANDALONE_H
#include <stddef.h>
#include <stdint.h>
/* Allocate SHN_COMMON symbols in the existing .bss of a single fkas object.
 * Do not call on objects intended for a multi-object linker. */
int fkas_materialize_common(uint8_t *image, size_t length);
#endif
