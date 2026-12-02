# Проверка C++-версии Metal Slug на ПК: сгенерированный код (build/cpp) +
# среда (cpp/) + плата ПК. Сборка:
#   cmake -S cpp/host -B build/cpp_host -G "Visual Studio 17 2022" -A x64
#   cmake --build build/cpp_host --config Release
cmake_minimum_required(VERSION 3.20)
project(ms_host CXX)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
file(GLOB GEN "${ROOT}/build/cpp/ms_code_*.cpp")
file(GLOB REG "${ROOT}/build/cpp/ms_reg*.cpp")
set(DLSIM dlsim.cpp "${ROOT}/src/object_video.cpp" "${ROOT}/src/object_assets.cpp" "${ROOT}/src/zoom_catalog.cpp" "${ROOT}/src/object_scene.cpp")
add_executable(ms_host main.cpp board.cpp ${DLSIM} "${ROOT}/cpp/ms_rt.cpp" "${ROOT}/cpp/ms_core.cpp" "${ROOT}/cpp/ms_system.cpp" ${REG}
               ${GEN} "${ROOT}/build/cpp/ms_tables.cpp")
target_include_directories(ms_host PRIVATE "${ROOT}/cpp" "${ROOT}/build/cpp")
set_source_files_properties(${DLSIM} PROPERTIES INCLUDE_DIRECTORIES "${ROOT}/include")
add_executable(ms_host_native_audio main.cpp board.cpp ${DLSIM} "${ROOT}/cpp/ms_rt.cpp" "${ROOT}/cpp/ms_core.cpp" "${ROOT}/cpp/ms_system.cpp" ${REG} ${GEN} "${ROOT}/build/cpp/ms_tables.cpp" "${ROOT}/src/native_sound.cpp")
target_include_directories(ms_host_native_audio PRIVATE "${ROOT}/cpp" "${ROOT}/build/cpp" "${ROOT}/include")
target_compile_definitions(ms_host_native_audio PRIVATE MS_NATIVE_AUDIO)
if(MSVC)
    target_compile_options(ms_host PRIVATE /O2 /bigobj /utf-8 /wd4100 /wd4189 /wd4702 /MP)
    target_compile_options(ms_host_native_audio PRIVATE /O2 /bigobj /utf-8 /wd4100 /wd4189 /wd4702 /MP)
endif()
