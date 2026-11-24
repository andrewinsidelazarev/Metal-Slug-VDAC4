idf_component_register(SRCS "prepare.c" INCLUDE_DIRS "../../../third_party/vdac4_sdk")
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -fvisibility=hidden)
