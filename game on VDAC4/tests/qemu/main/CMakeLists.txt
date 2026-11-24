set(COPRO "E:/zx/Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/BL616/copro")
idf_component_register(SRCS main.c ../../slot1_unused.c "${COPRO}/ft_copro.c" "${COPRO}/ft_inflate.c"
    INCLUDE_DIRS ../../../third_party/vdac4_sdk "${COPRO}" PRIV_REQUIRES elf_loader esp_timer)
