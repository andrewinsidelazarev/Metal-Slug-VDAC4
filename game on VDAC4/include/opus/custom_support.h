// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

// The sole audio task supplies the scratch allocation before entering Opus.
extern char* scratch_ptr;
#define OVERRIDE_OPUS_ALLOC_SCRATCH
static inline void* opus_alloc_scratch(size_t size){(void)size;return scratch_ptr;}
