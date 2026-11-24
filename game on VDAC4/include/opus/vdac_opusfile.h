// SPDX-License-Identifier: MIT
#pragma once
// Keep the upstream API local to the module so the ELF discards stdio entry points.
#define OP_GNUC_PREREQ(major, minor) 0