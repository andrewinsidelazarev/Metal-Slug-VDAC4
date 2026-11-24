cmake_minimum_required(VERSION 3.21)
project(mslug_vdac4_host C CXX)
set(CMAKE_C_STANDARD 11)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(NG "${ROOT}/third_party/metalslug/neogeorecomp")
set(GAME "${ROOT}/third_party/metalslug/src")
add_subdirectory("${NG}" toolkit EXCLUDE_FROM_ALL)
add_library(mslug_audio_capture SHARED audio_capture.c "${NG}/src/ym2610.cpp")
target_include_directories(mslug_audio_capture PRIVATE "${NG}/src" "${NG}/include" "${NG}/ext/z80")
target_link_libraries(mslug_audio_capture PRIVATE z80core ymfm)
add_library(mslug_audio_bank_host SHARED audio_bank_host.cpp "${ROOT}/src/audio_bank.cpp" "${ROOT}/third_party/foxen_flac/foxen-flac.c")
target_include_directories(mslug_audio_bank_host PRIVATE "${ROOT}/include" "${ROOT}/third_party/foxen_flac")
target_compile_features(mslug_audio_bank_host PRIVATE cxx_std_17)
add_executable(mslug_compact_recomp "${ROOT}/build/compact_recomp.c" "${GAME}/recomp_main.c" "${GAME}/game.c")
target_include_directories(mslug_compact_recomp PRIVATE "${NG}/tools/m68krecomp" "${NG}/src" "${GAME}")
target_link_libraries(mslug_compact_recomp PRIVATE m68krecomp_core)
set(GEN "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN}")
set(ENTRIES "${ROOT}/build/entries.txt")
if(NOT EXISTS "${ENTRIES}")
    file(WRITE "${ENTRIES}" "")
endif()
set(GENERATED "${GEN}/recomp_table.c")
foreach(i RANGE 0 15)
    if(i LESS 10)
        list(APPEND GENERATED "${GEN}/recomp_0${i}.c")
    else()
        list(APPEND GENERATED "${GEN}/recomp_${i}.c")
    endif()
endforeach()
add_custom_command(OUTPUT "${ROOT}/build/target_runtime/target_video.c"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/target_video.py"
    DEPENDS "${NG}/src/video.c" "${ROOT}/tools/target_video.py")
add_executable(mslug_plan_native "native_main.c" "${GAME}/game.c" "fixed_io.c"
    "${ROOT}/src/native_exec.c" "paged_bridge.cpp" "${ROOT}/src/paged_rom.cpp"
    "${ROOT}/src/video_plan.cpp" "${ROOT}/build/target_runtime/target_video.c"
    "${ROOT}/build/target_runtime/target_bus.c" "${ROOT}/build/target_runtime/audit_platform.c"
    "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_plan_native PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${ROOT}/include")
target_compile_definitions(mslug_plan_native PRIVATE MS_PAGED_PROM MS_SHADOW_PLAN _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_plan_native PRIVATE neogeorecomp)
add_executable(mslug_ft_host "native_main.c" "${GAME}/game.c" "fixed_io.c" "ft_bridge.cpp"
    "${ROOT}/src/ft_texture_cache.cpp"
    "${ROOT}/src/native_exec.c" "paged_bridge.cpp" "${ROOT}/src/paged_rom.cpp"
    "${ROOT}/src/video_plan.cpp" "${ROOT}/src/ft_video.cpp" "${ROOT}/src/async_assets.cpp"
    "${ROOT}/build/target_runtime/target_video.c" "${ROOT}/build/target_runtime/target_bus.c"
    "${ROOT}/build/target_runtime/audit_platform.c" "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_ft_host PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${ROOT}/include")
target_compile_features(mslug_ft_host PRIVATE cxx_std_17)
target_compile_definitions(mslug_ft_host PRIVATE MS_PAGED_PROM MS_SHADOW_PLAN MS_FT_HOST _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_ft_host PRIVATE neogeorecomp)
add_executable(mslug_hq_host "native_main.c" "${GAME}/game.c" "fixed_io.c" "ft_bridge.cpp"
    "${ROOT}/src/ft_texture_cache.cpp" "${ROOT}/src/ft_video.cpp" "${ROOT}/src/ft_hq_video.cpp" "${ROOT}/src/hq_assets.cpp"
    "${ROOT}/third_party/em_inflate/em_inflate.c" "${ROOT}/src/native_exec.c" "paged_bridge.cpp" "${ROOT}/src/paged_rom.cpp"
    "${ROOT}/src/video_plan.cpp" "${ROOT}/src/async_assets.cpp" "${ROOT}/build/target_runtime/target_video.c"
    "${ROOT}/build/target_runtime/target_bus.c" "${ROOT}/build/target_runtime/audit_platform.c"
    "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_hq_host PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${ROOT}/include" "${ROOT}/third_party/em_inflate")
target_compile_features(mslug_hq_host PRIVATE cxx_std_17)
target_compile_definitions(mslug_hq_host PRIVATE MS_PAGED_PROM MS_SHADOW_PLAN MS_FT_HOST MS_HQ_RENDER _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_hq_host PRIVATE neogeorecomp)
target_sources(mslug_hq_host PRIVATE "${ROOT}/build/target_runtime/target_lspc.c")
target_sources(mslug_hq_host PRIVATE "${ROOT}/src/ft_pair_video.cpp")
add_executable(mslug_hq_catalog "native_main.c" hq_catalog.cpp "${GAME}/game.c" "fixed_io.c"
    "${ROOT}/src/native_exec.c" "paged_bridge.cpp" "${ROOT}/src/paged_rom.cpp"
    "${ROOT}/src/video_plan.cpp" "${ROOT}/build/target_runtime/target_video.c"
    "${ROOT}/build/target_runtime/target_bus.c" "${ROOT}/build/target_runtime/audit_platform.c"
    "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_hq_catalog PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${ROOT}/include")
target_compile_features(mslug_hq_catalog PRIVATE cxx_std_17)
target_compile_definitions(mslug_hq_catalog PRIVATE MS_PAGED_PROM MS_SHADOW_PLAN MS_FT_HOST _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_hq_catalog PRIVATE neogeorecomp)
add_custom_command(OUTPUT ${GENERATED} "${GEN}/recomp_common.h"
    COMMAND mslug_compact_recomp --rom-path "${ROOT}/build/roms" --out "${GEN}" --files 16 --entries "${ENTRIES}"
    DEPENDS mslug_compact_recomp "${ENTRIES}"
    COMMENT "Translating 68000 into unique ROM-page C blocks")
set(PAGE_SOURCES ${GENERATED})
list(REMOVE_ITEM PAGE_SOURCES "${GEN}/recomp_table.c")
add_library(ms_pages OBJECT ${PAGE_SOURCES})
target_include_directories(ms_pages PRIVATE "${NG}/include" "${GEN}")
target_compile_definitions(ms_pages PRIVATE _CRT_SECURE_NO_WARNINGS)
add_executable(mslug_host "${GAME}/main.c" "${GAME}/game.c" "${GEN}/recomp_table.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_host PRIVATE "${GAME}" "${GEN}")
target_compile_definitions(mslug_host PRIVATE MSLUG_HAVE_RECOMP _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_host PRIVATE neogeorecomp)
add_custom_command(OUTPUT "${ROOT}/build/target_runtime/verify_late_exec.c"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/make_late_verify.py"
    DEPENDS "${ROOT}/tools/make_late_verify.py" "${NG}/src/exec.c")
add_executable(mslug_late_verify "${GAME}/main.c" "${GAME}/game.c" "${GEN}/recomp_table.c"
    "${ROOT}/build/target_runtime/verify_late_exec.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_late_verify PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${NG}/ext/musashi")
target_compile_definitions(mslug_late_verify PRIVATE MSLUG_HAVE_RECOMP _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_late_verify PRIVATE neogeorecomp)
if(MSVC)
    target_compile_options(mslug_compact_recomp PRIVATE /wd4996)
    set_source_files_properties(${GENERATED} PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()
enable_testing()
add_executable(async_assets_test "${ROOT}/src/async_assets.cpp" "${ROOT}/tests/async_assets_test.cpp")
target_include_directories(async_assets_test PRIVATE "${ROOT}/include")
target_compile_features(async_assets_test PRIVATE cxx_std_17)
add_test(NAME async_assets COMMAND async_assets_test)
add_executable(controls_test "${ROOT}/src/controls.cpp" "${ROOT}/tests/controls_test.cpp")
target_include_directories(controls_test PRIVATE "${ROOT}/include")
add_test(NAME controls COMMAND controls_test)
add_executable(pcm_level_test "${ROOT}/tests/pcm_level_test.cpp")
target_include_directories(pcm_level_test PRIVATE "${ROOT}/third_party/vdac4_sdk")
if(MSVC)
    target_compile_options(pcm_level_test PRIVATE /UNDEBUG)
endif()
add_test(NAME pcm_level COMMAND pcm_level_test)
add_executable(sound_status_test "${ROOT}/tests/sound_status_test.cpp" "${ROOT}/target/esp/main/sound_status.c" "${NG}/src/ym2610.cpp")
target_include_directories(sound_status_test PRIVATE "${ROOT}/include")
target_link_libraries(sound_status_test PRIVATE ymfm)
if(MSVC)
    target_compile_options(sound_status_test PRIVATE /UNDEBUG)
endif()
add_test(NAME sound_status COMMAND sound_status_test)
add_executable(ft_texture_cache_test "${ROOT}/tests/ft_texture_cache_test.cpp" "${ROOT}/src/ft_texture_cache.cpp")
target_include_directories(ft_texture_cache_test PRIVATE "${ROOT}/include")
if(MSVC)
    target_compile_options(ft_texture_cache_test PRIVATE /UNDEBUG)
endif()
add_test(NAME ft_texture_cache COMMAND ft_texture_cache_test)
add_executable(ym_jobs_test "${ROOT}/tests/ym_jobs_test.cpp" "${ROOT}/target/esp/main/ym_jobs.cpp" "${ROOT}/build/target_runtime/target_ym2610.cpp")
target_include_directories(ym_jobs_test PRIVATE "${ROOT}/target/esp/main" "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk")
target_compile_features(ym_jobs_test PRIVATE cxx_std_17)
target_compile_definitions(ym_jobs_test PRIVATE MS_ASYNC_YM)
target_link_libraries(ym_jobs_test PRIVATE ymfm)
add_test(NAME ym_jobs COMMAND ym_jobs_test)
set(VDAC4_COPRO "E:/zx/Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/BL616/copro")
add_executable(ft_commands_test "${ROOT}/tests/ft_commands_test.cpp" "${ROOT}/tests/slot1_unused.c" "${ROOT}/src/ft_commands.cpp"
    "${VDAC4_COPRO}/ft_copro.c" "${VDAC4_COPRO}/ft_inflate.c" "${VDAC4_COPRO}/test/copro_sim.c")
target_include_directories(ft_commands_test PRIVATE "${ROOT}/include" "${VDAC4_COPRO}")
target_compile_features(ft_commands_test PRIVATE c_std_11 cxx_std_17)
add_test(NAME ft_commands COMMAND ft_commands_test)
add_library(vdac4_platform OBJECT "${ROOT}/src/async_assets.cpp" "${ROOT}/src/controls.cpp" "${ROOT}/src/vdac4_asset_worker.cpp")
target_include_directories(vdac4_platform PRIVATE "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk")
target_compile_features(vdac4_platform PRIVATE cxx_std_17)
set(NATIVE_GENERATED ${GENERATED})
list(REMOVE_ITEM NATIVE_GENERATED "${GEN}/recomp_table.c")
add_custom_command(OUTPUT "${GEN}/target_lookup.c"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/generate_target_lookup.py"
    DEPENDS ${GENERATED} "${ROOT}/tools/generate_target_lookup.py")
add_executable(mslug_native "native_main.c" "${GAME}/game.c" "${ROOT}/src/native_exec.c"
    "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_native PRIVATE "${GAME}" "${GEN}" "${NG}/src")
target_compile_definitions(mslug_native PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_native PRIVATE neogeorecomp)
add_executable(file_channel_test "${ROOT}/src/file_channel.cpp" "${ROOT}/tests/file_channel_test.cpp")
target_include_directories(file_channel_test PRIVATE "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk")
target_compile_features(file_channel_test PRIVATE cxx_std_17)
add_test(NAME file_channel COMMAND file_channel_test)
add_executable(paged_rom_test "${ROOT}/tests/paged_rom_test.cpp" "${ROOT}/src/paged_rom.cpp")
target_include_directories(paged_rom_test PRIVATE "${ROOT}/include")
add_test(NAME paged_rom COMMAND paged_rom_test)
add_executable(native_wait_test "${ROOT}/tests/native_wait_test.cpp" "${ROOT}/src/native_wait.c")
target_include_directories(native_wait_test PRIVATE "${ROOT}/include" "${NG}/include" "${NG}/src")
target_compile_features(native_wait_test PRIVATE cxx_std_17)
add_test(NAME native_wait COMMAND native_wait_test)
add_executable(palette_cache_test "${ROOT}/tests/palette_cache_test.cpp" "${ROOT}/src/ft_hq_video.cpp" "${ROOT}/src/ft_pair_video.cpp"
    "${ROOT}/src/ft_video.cpp" "${ROOT}/src/ft_texture_cache.cpp" "${ROOT}/src/hq_assets.cpp" "${ROOT}/src/video_plan.cpp" "${ROOT}/third_party/em_inflate/em_inflate.c")
target_include_directories(palette_cache_test PRIVATE "${ROOT}/include" "${ROOT}/third_party/em_inflate")
target_compile_features(palette_cache_test PRIVATE cxx_std_17)
add_executable(hq_pipeline_test "${ROOT}/tests/hq_pipeline_test.cpp" "${ROOT}/src/hq_assets.cpp" "${ROOT}/third_party/em_inflate/em_inflate.c")
target_include_directories(hq_pipeline_test PRIVATE "${ROOT}/include" "${ROOT}/third_party/em_inflate")
target_compile_features(hq_pipeline_test PRIVATE cxx_std_17)
add_custom_command(OUTPUT "${ROOT}/build/native/fixtures/hq-stress.dat"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/make_hq_stress_fixture.py"
    DEPENDS "${ROOT}/tools/make_hq_stress_fixture.py")
add_custom_target(hq_pipeline_fixture DEPENDS "${ROOT}/build/native/fixtures/hq-stress.dat")
add_dependencies(hq_pipeline_test hq_pipeline_fixture)
add_test(NAME hq_pipeline COMMAND hq_pipeline_test)
set_tests_properties(hq_pipeline PROPERTIES WORKING_DIRECTORY "${ROOT}" TIMEOUT 90)
add_custom_command(OUTPUT "${ROOT}/build/target_runtime/target_bus.c" "${ROOT}/build/target_runtime/target_lspc.c"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/target_runtime.py"
    DEPENDS "${NG}/src/bus.c" "${ROOT}/tools/target_runtime.py")
add_executable(mslug_paged_native "native_main.c" "${GAME}/game.c" "${ROOT}/src/native_exec.c"
    "paged_bridge.cpp" "${ROOT}/src/paged_rom.cpp"
    "${ROOT}/build/target_runtime/target_bus.c" "${GEN}/target_lookup.c" $<TARGET_OBJECTS:ms_pages>)
target_include_directories(mslug_paged_native PRIVATE "${GAME}" "${GEN}" "${NG}/src" "${ROOT}/include")
target_compile_definitions(mslug_paged_native PRIVATE MS_PAGED_PROM _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_paged_native PRIVATE neogeorecomp)
add_custom_command(OUTPUT "${ROOT}/build/target_runtime/audit_platform.c"
    COMMAND "C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe" "${ROOT}/tools/audit_platform.py"
    DEPENDS "${NG}/src/platform.c" "${ROOT}/tools/audit_platform.py")
foreach(player mslug_host mslug_native mslug_paged_native mslug_late_verify)
    target_sources(${player} PRIVATE "fixed_io.c" "${ROOT}/build/target_runtime/audit_platform.c")
    target_include_directories(${player} PRIVATE "${NG}/src")
endforeach()

set(MODULES "${ROOT}/build/modules")
set(RUNTIME "${ROOT}/build/target_runtime")
if(EXISTS "${MODULES}/entry0.c")
foreach(group RANGE 0 3)
    math(EXPR first "${group} * 4")
    math(EXPR last "${first} + 3")
    set(MODULE_SOURCES "${MODULES}/entry${group}.c")
    foreach(part RANGE ${first} ${last})
        if(part LESS 10)
            list(APPEND MODULE_SOURCES "${MODULES}/recomp_0${part}.c")
        else()
            list(APPEND MODULE_SOURCES "${MODULES}/recomp_${part}.c")
        endif()
    endforeach()
    add_library(MSCODE${group} SHARED ${MODULE_SOURCES})
    target_include_directories(MSCODE${group} PRIVATE "${MODULES}/include" "${ROOT}/include" "${NG}/include")
    target_compile_definitions(MSCODE${group} PRIVATE NG_TARGET)
endforeach()
add_executable(ym_memory_probe "${ROOT}/tests/ym_memory_probe.cpp" "${RUNTIME}/target_ym2610.cpp")
target_link_libraries(ym_memory_probe PRIVATE ymfm)
add_test(NAME ym_memory COMMAND ym_memory_probe)
add_executable(module_integration module_integration.cpp app_entry.cpp
    "${ROOT}/src/ft_hq_video.cpp" "${ROOT}/src/ft_pair_video.cpp" "${ROOT}/src/hq_assets.cpp" "${ROOT}/third_party/em_inflate/em_inflate.c"
    "${ROOT}/src/ft_commands.cpp"
    "${ROOT}/target/esp/main/audio.cpp" "${ROOT}/target/esp/main/sound_status.c"
    "${ROOT}/src/audio_bank.cpp" "${ROOT}/third_party/foxen_flac/foxen-flac.c"
    "${ROOT}/src/ft_texture_cache.cpp"
    "${ROOT}/target/esp/main/game.cpp" "${ROOT}/target/esp/main/gpu.cpp" "${ROOT}/target/esp/main/modules.cpp"
    "${ROOT}/src/file_channel.cpp" "${ROOT}/src/async_assets.cpp" "${ROOT}/src/vdac4_asset_worker.cpp"
    "${ROOT}/src/controls.cpp" "${ROOT}/src/paged_rom.cpp" "${ROOT}/src/video_plan.cpp" "${ROOT}/src/ft_video.cpp"
    "${ROOT}/src/native_exec.c" "${RUNTIME}/target_bus.c" "${RUNTIME}/target_video.c" "${RUNTIME}/target_io.c"
    "${RUNTIME}/target_z80.c" "${NG}/src/cpu.c" "${RUNTIME}/target_lspc.c" "${RUNTIME}/target_sound.c")
target_include_directories(module_integration PRIVATE "${ROOT}/target/esp/main" "${ROOT}/include" "${ROOT}/third_party/vdac4_sdk"
    "${ROOT}/third_party/em_inflate" "${ROOT}/third_party/foxen_flac"
    "${ROOT}/build/launcher" "${RUNTIME}" "${NG}/include" "${NG}/src" "${NG}/ext/z80")
target_compile_definitions(module_integration PRIVATE NG_TARGET MS_HOST_INTEGRATION _CRT_SECURE_NO_WARNINGS)
target_compile_features(module_integration PRIVATE cxx_std_17)
target_sources(module_integration PRIVATE "${ROOT}/src/native_wait.c")
set(VDAC4_FIRMWARE "E:/zx/Tang Nano 20k VDAC/VDAC4/ESP32 S3 Zero N8R8/Firmware")
target_sources(module_integration PRIVATE "${VDAC4_FIRMWARE}/src/zm_cache.cpp" "${VDAC4_FIRMWARE}/src/elf_image.cpp")
target_include_directories(module_integration PRIVATE "${VDAC4_FIRMWARE}/include")
add_dependencies(module_integration MSCODE0 MSCODE1 MSCODE2 MSCODE3)
add_executable(mslug_module_native native_main.c "${GAME}/game.c" fixed_io.c native_modules_bridge.cpp
    "${ROOT}/src/native_exec.c" paged_bridge.cpp "${ROOT}/src/paged_rom.cpp"
    "${RUNTIME}/target_bus.c" "${RUNTIME}/audit_platform.c")
target_include_directories(mslug_module_native PRIVATE "${GAME}" "${NG}/src" "${ROOT}/include")
target_compile_definitions(mslug_module_native PRIVATE MS_PAGED_PROM _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_module_native PRIVATE neogeorecomp)
target_sources(mslug_module_native PRIVATE "${ROOT}/src/native_wait.c")
add_dependencies(mslug_module_native MSCODE0 MSCODE1 MSCODE2 MSCODE3)
add_executable(mslug_audio_trace native_main.c "${GAME}/game.c" fixed_io.c native_modules_bridge.cpp audio_trace.c
    "${ROOT}/src/native_exec.c" paged_bridge.cpp "${ROOT}/src/paged_rom.cpp"
    "${RUNTIME}/target_bus.c" "${RUNTIME}/audit_platform.c")
target_include_directories(mslug_audio_trace PRIVATE "${GAME}" "${NG}/src" "${ROOT}/include" "${NG}/ext/z80")
target_compile_definitions(mslug_audio_trace PRIVATE MS_PAGED_PROM _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_audio_trace PRIVATE neogeorecomp)
target_sources(mslug_audio_trace PRIVATE "${ROOT}/src/native_wait.c")
add_dependencies(mslug_audio_trace MSCODE0 MSCODE1 MSCODE2 MSCODE3)
add_executable(mslug_audio_shadow native_main.c "${GAME}/game.c" fixed_io.c native_modules_bridge.cpp audio_shadow_audit.c
    "${RUNTIME}/target_sound.c" "${ROOT}/target/esp/main/sound_status.c" "${RUNTIME}/target_z80.c"
    "${ROOT}/src/native_exec.c" paged_bridge.cpp "${ROOT}/src/paged_rom.cpp"
    "${RUNTIME}/target_bus.c" "${RUNTIME}/audit_platform.c")
target_include_directories(mslug_audio_shadow PRIVATE "${GAME}" "${NG}/src" "${ROOT}/include" "${NG}/ext/z80")
target_compile_definitions(mslug_audio_shadow PRIVATE MS_PAGED_PROM _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mslug_audio_shadow PRIVATE neogeorecomp)
target_sources(mslug_audio_shadow PRIVATE "${ROOT}/src/native_wait.c")
add_dependencies(mslug_audio_shadow MSCODE0 MSCODE1 MSCODE2 MSCODE3)
endif()
