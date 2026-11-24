/* The public ELF loader packs .data, .rodata, .data.rel.ro and .bss without
 * honoring sh_addralign between them. Pad each section to eight bytes so its
 * packed address retains the alignment required by pointers/64-bit values. */
SECTIONS
{
  .rodata : ALIGN(8) { *(.rodata .rodata.* .gnu.linkonce.r.*) . = ALIGN(8); }
  .data.rel.ro : ALIGN(8) { *(.data.rel.ro.local* .data.rel.ro .data.rel.ro.*) . = ALIGN(8); }
  .data : ALIGN(8) { *(.data .data.* .gnu.linkonce.d.*) . = ALIGN(8); }
}
INSERT AFTER .text;
