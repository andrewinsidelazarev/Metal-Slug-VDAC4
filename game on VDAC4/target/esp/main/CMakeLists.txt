get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NG "${ROOT}/third_party/metalslug/neogeorecomp")
set(GEN "${ROOT}/build/native/generated")
set(RUNTIME "${ROOT}/build/target_runtime")
if(NOT CMAKE_SCRIPT_MODE_FILE)
    include("${ROOT}/tools/opus_audio.cmake")
endif()
set(SOURCES audio_libc.cpp ${OPUS_AUDIO_SOURCES} app.cpp game.cpp board.cpp gpu.cpp object_gpu.cpp object_state.c cpp_abi.cpp modules.cpp audio.cpp native_sound.cpp
    "${ROOT}/cpp/ms_core.cpp" "${ROOT}/cpp/ms_rt.cpp" "${ROOT}/cpp/ms_system.cpp" "${ROOT}/build/cpp/ms_tables.cpp"
    "${ROOT}/src/ft_commands.cpp"
    "${ROOT}/src/ft_upload_cache.cpp"
    "${ROOT}/src/object_assets.cpp"
    "${ROOT}/src/zoom_catalog.cpp"
    "${ROOT}/src/object_scene.cpp"
    "${ROOT}/src/object_hud.cpp"
    "${ROOT}/src/object_video.cpp"
    "${ROOT}/src/object_dma.cpp"
    "${ROOT}/src/file_channel.cpp" "${ROOT}/src/async_assets.cpp" "${ROOT}/src/vdac4_asset_worker.cpp"
    "${ROOT}/src/controls.cpp" "${ROOT}/src/paged_rom.cpp" "${ROOT}/src/packed_prom.cpp" "${ROOT}/src/hot_prom.cpp"
    "${ROOT}/third_party/em_inflate/em_inflate.c"
    "${ROOT}/src/native_exec.c"
    "${RUNTIME}/target_bus.c"
    "${NG}/src/cpu.c" "${RUNTIME}/target_lspc.c" "${RUNTIME}/target_io.c"
    "${ROOT}/src/native_sound.cpp" "${ROOT}/src/audio_bank.cpp" "${ROOT}/third_party/foxen_flac/foxen-flac.c")
idf_component_register(SRCS ${SOURCES} INCLUDE_DIRS ${OPUS_AUDIO_INCLUDES} "." "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk" "${ROOT}/third_party/em_inflate" "${ROOT}/third_party/foxen_flac"
    "${ROOT}/cpp" "${ROOT}/build/cpp" "${NG}/include" "${NG}/src" "${GEN}" "${RUNTIME}" "${ROOT}/build/launcher")
target_compile_definitions(${COMPONENT_LIB} PRIVATE NG_TARGET NDEBUG)
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -fvisibility=hidden -fno-strict-aliasing -fwrapv -fstack-usage
    -Wno-unused-function -Wno-unused-variable -Wno-format
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti;-fno-threadsafe-statics>)
# Подготовка кадра (ObjectVideo) на CPU1 — горячий цикл по сотням прямоугольников за кадр:
# с -O2 GCC встраивает мелкие лямбды проверок и вывода слов, которые при -Os вызывались.
set_source_files_properties("${ROOT}/src/object_video.cpp" PROPERTIES COMPILE_OPTIONS "-O2")
