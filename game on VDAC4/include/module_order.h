// SPDX-License-Identifier: MIT
#pragma once
// Descending stored ELF size lets the firmware reuse the temporary input hole.
// Loading smaller CODE2 before CODE3 strands that hole and can fail relocation.
#define MS_MODULE_BOOT_ORDER 0,3,1,2,4
#define MS_CODE_RAM_MODULE 4
#define MS_CODE_RAM_BYTES 16128u
// имена модулей в кэше ESP по номеру модуля (по их байтам)
#define MS_MODULE_CACHE_NAMES "M0SCWNGV.ELF","M1VXH2IN.ELF","M24K5XKJ.ELF","M3D4JKNU.ELF","M4ILVHFN.ELF"
