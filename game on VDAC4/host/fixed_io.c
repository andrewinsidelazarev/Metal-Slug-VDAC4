// SPDX-License-Identifier: MIT
// Host comparison only: make the real-time-clock input identical in both runs.
#include <time.h>
#define time(pointer) ((time_t)1794614400)
#include "../third_party/metalslug/neogeorecomp/src/io.c"
