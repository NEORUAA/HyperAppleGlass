cmake_minimum_required(VERSION 3.22)
project(hyperappleglass LANGUAGES C CXX)

if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "HyperAppleGlass requires Android arm64-v8a")
endif()

include(FetchContent)
set(CMAKE_TLS_VERIFY ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(Plugin.SymbolResolver OFF CACHE BOOL "Build Dobby's symbol resolver")
FetchContent_Declare(dobby
    URL https://codeload.github.com/JingMatrix/Dobby/tar.gz/05a09ac6807a6bb1726350e40ea4b127c1c79809
    URL_HASH SHA256=d8a8e8b6b3a07fe761dab3046e13f1ebaea6e40e9e3c65c71bab5370368f014d)
FetchContent_GetProperties(dobby)
if(NOT dobby_POPULATED)
    FetchContent_Populate(dobby)
    add_subdirectory("${dobby_SOURCE_DIR}" "${dobby_BINARY_DIR}" EXCLUDE_FROM_ALL)
endif()
target_compile_options(dobby_static PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:-mbranch-protection=standard>)

set(src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(exports "${src_dir}/exports.map")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(glslc NAMES glslc
    PATHS "${CMAKE_ANDROID_NDK}/shader-tools/${ANDROID_HOST_TAG}")
if(NOT glslc)
    file(GLOB ndk_glslc "${CMAKE_ANDROID_NDK}/shader-tools/*/glslc")
    list(GET ndk_glslc 0 glslc)
endif()
get_filename_component(shader_tools_dir "${glslc}" DIRECTORY)
find_program(spirv_val NAMES spirv-val HINTS "${shader_tools_dir}")
if(spirv_val)
    set(spirv_validation --spirv-val "${spirv_val}")
endif()
set(hyos_shaders "${CMAKE_CURRENT_BINARY_DIR}/hyos_shader_spirv.h")
add_custom_command(OUTPUT "${hyos_shaders}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_hyos_shaders.py"
            --glslc "${glslc}" ${spirv_validation} --output "${hyos_shaders}"
    DEPENDS tools/build_hyos_shaders.py src/glasmio_kernels.h
            src/shaders/hyos_glass.frag src/shaders/hyos_downsample.frag src/shaders/hyos_fullscreen.vert
    VERBATIM)

add_library(hyperappleglass SHARED
    "${hyos_shaders}"
    "${src_dir}/demo_hwui_profile.cpp"
    "${src_dir}/demo_renderer.cpp"
    "${src_dir}/entry.cpp"
    "${src_dir}/glass_hooks.cpp"
    "${src_dir}/hyos_glass_atlas.cpp"
    "${src_dir}/hyos_glass_material.cpp"
    "${src_dir}/hyos_glass_profile.cpp"
    "${src_dir}/window_backdrop.cpp")
set_target_properties(hyperappleglass PROPERTIES
    PREFIX ""
    OUTPUT_NAME "arm64-v8a"
    LINK_DEPENDS "${exports}")
target_include_directories(hyperappleglass PRIVATE "${src_dir}" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(hyperappleglass PRIVATE cxx_std_20)
target_compile_options(hyperappleglass PRIVATE
    -Wall -Wextra -Werror -fvisibility=hidden -fvisibility-inlines-hidden
    -mbranch-protection=standard)
target_link_options(hyperappleglass PRIVATE
    "LINKER:--exclude-libs,ALL"
    "LINKER:--version-script,${exports}")
target_link_libraries(hyperappleglass PRIVATE dobby_static android log dl)

add_executable(system_packages "${src_dir}/system_packages.cpp")
target_compile_features(system_packages PRIVATE cxx_std_20)
target_compile_options(system_packages PRIVATE -Wall -Wextra -Werror -mbranch-protection=standard)
set_target_properties(system_packages PROPERTIES OUTPUT_NAME "system-packages")

add_executable(clarity_shm "${src_dir}/clarity_shm_main.cpp")
target_include_directories(clarity_shm PRIVATE "${src_dir}")
target_compile_features(clarity_shm PRIVATE cxx_std_20)
target_compile_options(clarity_shm PRIVATE -Wall -Wextra -Werror -mbranch-protection=standard)
set_target_properties(clarity_shm PROPERTIES OUTPUT_NAME "clarity-shm")

install(TARGETS hyperappleglass LIBRARY DESTINATION zygisk)
install(TARGETS system_packages clarity_shm RUNTIME DESTINATION .)
install(FILES
    module/module.prop
    module/customize.sh
    module/post-fs-data.sh
    module/service.sh
    module/zn_modules.txt
    module/skip_mount
    DESTINATION .)
install(DIRECTORY module/webroot DESTINATION .)
install(FILES
    LICENSE
    licenses/THIRD_PARTY_NOTICES
    licenses/ZYGISK_NOTICES
    DESTINATION licenses)
install(FILES "${dobby_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME Dobby-Apache-2.0.txt)
