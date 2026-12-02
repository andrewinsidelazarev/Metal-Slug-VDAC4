get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NG "${ROOT}/third_party/metalslug/neogeorecomp")
set(GEN "${ROOT}/build/native/generated")
set(RUNTIME "${ROOT}/build/target_runtime")
if(NOT CMAKE_SCRIPT_MODE_FILE)
    include("${ROOT}/tools/opus_audio.cmake")
endif()
set(SOURCES audio_libc.cpp ${OPUS_AUDIO_SOURCES} app.cpp usb_dat.cpp game.cpp board.cpp gpu.cpp object_gpu.cpp object_state.c cpp_abi.cpp modules.cpp audio.cpp native_sound.cpp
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
# Сверка нового ObjectVideo с эталоном k21j в эмуляторе: idf.py -D MS_VIDEO_VERIFY=1 в отдельной папке сборки.
if(MS_VIDEO_VERIFY)
    list(APPEND SOURCES "${ROOT}/verify/object_video_ref.cpp")
endif()
idf_component_register(SRCS ${SOURCES} INCLUDE_DIRS ${OPUS_AUDIO_INCLUDES} "." "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk" "${ROOT}/third_party/em_inflate" "${ROOT}/third_party/foxen_flac"
    "${ROOT}/cpp" "${ROOT}/build/cpp" "${NG}/include" "${NG}/src" "${GEN}" "${RUNTIME}" "${ROOT}/build/launcher")
target_compile_definitions(${COMPONENT_LIB} PRIVATE NG_TARGET NDEBUG)
# Трассировка обмена с Evo для эмулятора: idf.py -D MS_LINK_TRACE=1 в отдельной папке сборки (build/esp-trace).
if(MS_LINK_TRACE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_LINK_TRACE=1)
endif()
# Замер стадий подготовки кадра для эмулятора: idf.py -D MS_PREP_PROF=1 в отдельной папке сборки (build/esp-prof).
# Проверка восстановления звука после искажённых чтений в эмуляторе: idf.py -D MS_AUDIO_CORRUPT_TEST=1.
if(MS_AUDIO_CORRUPT_TEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_AUDIO_CORRUPT_TEST=1)
endif()
if(MS_PREP_PROF)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_PREP_PROF=1)
endif()
# Опыт с порогом «холодного» банка для упреждения (кадров без показа), по умолчанию 120: idf.py -D MS_CAPTURED_COLD=600.
if(MS_CAPTURED_COLD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_CAPTURED_COLD=${MS_CAPTURED_COLD})
endif()
# Опыт: «горячие» банки (вернулись вскоре после вытеснения) не вытесняются упреждением и уходят последними: -D MS_DMA_HEAT=1.
if(DEFINED MS_DMA_HEAT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_DMA_HEAT=${MS_DMA_HEAT})
endif()
# Диагностика: строка «MS EC» состава RAM_G в каждом окне: -D MS_RAMG_COMPOSITION=1.
if(MS_RAMG_COMPOSITION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_RAMG_COMPOSITION=1)
endif()
# Запись банков по положению в уровне для плана подкачки (эмулятор): idf.py -D MS_LEVEL_RECORD=1 в build/esp-rec.
if(MS_LEVEL_RECORD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_LEVEL_RECORD=1)
endif()
# Запись кусков графики по кадрам для перепаковки DAT: idf.py -D MS_GFX_RECORD=1 в отдельной папке сборки (build/esp-rec).
if(MS_GFX_RECORD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_GFX_RECORD=1)
endif()
# Сборка-регистратор столбцов со сжатием, которых нет в каталоге ZCOL (строки «MS ZR»/«MS ZC»): idf.py -D MS_ZCOL_RECORD=1.
if(MS_ZCOL_RECORD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_ZCOL_RECORD=1)
endif()
if(MS_VIDEO_VERIFY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MS_VIDEO_VERIFY=1)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${ROOT}/verify")
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -fvisibility=hidden -fno-strict-aliasing -fwrapv -fstack-usage
    -Wno-unused-function -Wno-unused-variable -Wno-format
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti;-fno-threadsafe-statics>)
# Подготовка кадра (ObjectVideo) на CPU1 — горячий цикл по сотням прямоугольников за кадр:
# с -O2 GCC встраивает мелкие лямбды проверок и вывода слов, которые при -Os вызывались.
if(MS_VIDEO_OS)
    # Опыт для эмулятора с промахами кэша команд: тот же код при -Os (idf.py -D MS_VIDEO_OS=1, своя папка сборки).
    set_source_files_properties("${ROOT}/src/object_video.cpp" PROPERTIES COMPILE_OPTIONS "-Os")
else()
    set_source_files_properties("${ROOT}/src/object_video.cpp" PROPERTIES COMPILE_OPTIONS "-O2")
endif()
# Звук (audio.cpp, audio_bank.cpp) — при -Os: код звука вытесняется из общего кэша команд между блоками
# и подгружается заново, так что размер кода дороже нескольких лишних команд (-O2 давал +25 % промахов кода).
# Горячие циклы (декодер IMA, фильтры замера громкости) встроены принудительно в самих файлах.
