// SPDX-License-Identifier: MIT
#pragma once
// Descending stored ELF size lets the firmware reuse the temporary input hole.
// Loading smaller CODE2 before CODE3 strands that hole and can fail relocation.
#define MS_MODULE_BOOT_ORDER 0,3,1,2,4
#define MS_CODE_RAM_MODULE 4
#define MS_CODE_RAM_BYTES 16128u
