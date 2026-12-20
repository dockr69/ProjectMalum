cmake_minimum_required(VERSION 3.20)
project(air2v3d LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(MESA_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/mesa-v3d" CACHE PATH "Path to Mesa source tree")
set(MESA_BUILD_DIR "${MESA_SRC_DIR}/build" CACHE PATH "Path to Mesa Meson build tree")

find_program(LLVM_CONFIG_BIN llvm-config REQUIRED)
execute_process(
    COMMAND ${LLVM_CONFIG_BIN} --cxxflags
    OUTPUT_VARIABLE LLVM_CXXFLAGS_RAW
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
execute_process(
    COMMAND ${LLVM_CONFIG_BIN} --ldflags --libs core bitreader irreader asmparser passes analysis transformutils scalaropts instcombine --system-libs
    OUTPUT_VARIABLE LLVM_LDFLAGS_RAW
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
# Filter out conflicting -std= flags from llvm-config
string(REGEX REPLACE "-std=c\\+\\+[0-9a-zA-Z]+" "" LLVM_CXXFLAGS_CLEAN "${LLVM_CXXFLAGS_RAW}")
separate_arguments(LLVM_CXXFLAGS_LIST UNIX_COMMAND "${LLVM_CXXFLAGS_CLEAN}")
separate_arguments(LLVM_LDFLAGS_LIST UNIX_COMMAND "${LLVM_LDFLAGS_RAW}")

set(MESA_INCLUDE_DIRS
    ${MESA_SRC_DIR}/include
    ${MESA_BUILD_DIR}/include
    ${MESA_SRC_DIR}/src
    ${MESA_BUILD_DIR}/src
    ${MESA_SRC_DIR}/src/broadcom
    ${MESA_BUILD_DIR}/src/broadcom
    ${MESA_SRC_DIR}/src/broadcom/common
    ${MESA_SRC_DIR}/src/broadcom/compiler
    ${MESA_BUILD_DIR}/src/broadcom/compiler
    ${MESA_SRC_DIR}/src/broadcom/qpu
    ${MESA_SRC_DIR}/src/broadcom/cle
    ${MESA_BUILD_DIR}/src/broadcom/cle
    ${MESA_SRC_DIR}/src/compiler
    ${MESA_BUILD_DIR}/src/compiler
    ${MESA_SRC_DIR}/src/compiler/nir
    ${MESA_BUILD_DIR}/src/compiler/nir
    ${MESA_SRC_DIR}/src/util
    ${MESA_BUILD_DIR}/src/util
    ${MESA_SRC_DIR}/src/util/format
    ${MESA_SRC_DIR}/src/gallium/include
    ${MESA_SRC_DIR}/src/gallium/auxiliary
)

set(MESA_ARCHIVES
    ${MESA_BUILD_DIR}/src/broadcom/compiler/libbroadcom_compiler.a
    ${MESA_BUILD_DIR}/src/broadcom/qpu/libbroadcom_qpu.a
    ${MESA_BUILD_DIR}/src/broadcom/libbroadcom_v3d.a
    ${MESA_BUILD_DIR}/src/broadcom/libbroadcom-v71.a
    ${MESA_BUILD_DIR}/src/broadcom/cle/libbroadcom_cle.a
    ${MESA_BUILD_DIR}/src/compiler/nir/libnir.a
    ${MESA_BUILD_DIR}/src/compiler/libcompiler.a
    ${MESA_BUILD_DIR}/src/util/libmesa_util.a
    ${MESA_BUILD_DIR}/src/util/libmesa_util_simd.a
    ${MESA_BUILD_DIR}/src/c11/impl/libmesa_util_c11.a
    ${MESA_BUILD_DIR}/src/util/blake3/libblake3.a
)

add_library(air2v3d STATIC
    src/air_module.cpp
    src/air_to_nir.cpp
    src/v3d_backend.cpp
    src/air2v3d_api.cpp
)

target_include_directories(air2v3d
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_include_directories(air2v3d SYSTEM PRIVATE ${MESA_INCLUDE_DIRS}
)

target_compile_definitions(air2v3d PRIVATE
    __STDC_CONSTANT_MACROS
    __STDC_FORMAT_MACROS
    __STDC_LIMIT_MACROS
    HAVE_PTHREAD
    USE_GCC_ATOMIC_BUILTINS
    HAVE___BUILTIN_CLZ
    HAVE___BUILTIN_CLZLL
    HAVE___BUILTIN_CTZ
    HAVE___BUILTIN_FFS
    HAVE___BUILTIN_FFSLL
    HAVE___BUILTIN_POPCOUNT
    HAVE___BUILTIN_POPCOUNTLL
    HAVE___BUILTIN_UNREACHABLE
    HAVE___BUILTIN_EXPECT
    HAVE_FUNC_ATTRIBUTE_PACKED
    HAVE_FUNC_ATTRIBUTE_UNUSED
    HAVE_FUNC_ATTRIBUTE_NORETURN
    HAVE_STRUCT_TIMESPEC
    MESA_DEBUG=0
    UTIL_ARCH_LITTLE_ENDIAN=1
    UTIL_ARCH_BIG_ENDIAN=0
)

target_compile_options(air2v3d PRIVATE
    ${LLVM_CXXFLAGS_LIST}
    -Wall -Wextra -Wno-unused-parameter -Wno-c99-designator -Wno-c++11-narrowing -Wno-missing-field-initializers
    -fno-rtti
)

# macOS/ld64 does not support -Wl,--start-group/--end-group (GNU ld only).
# The MESA_ARCHIVES have no circular dependencies, so a plain left-to-right
# link order resolves correctly.
# Homebrew's zstd lives in /opt/homebrew/lib, outside ld64's default search
# path; find_library resolves it portably (Linux picks up the system copy).
find_library(ZSTD_LIBRARY NAMES zstd REQUIRED)
target_link_libraries(air2v3d PUBLIC
    ${MESA_ARCHIVES}
    ${LLVM_LDFLAGS_LIST}
    ${ZSTD_LIBRARY} z m pthread dl
)

add_executable(air2v3d-cli src/main.cpp)
target_link_libraries(air2v3d-cli PRIVATE air2v3d)

enable_testing()
add_executable(test_air2v3d tests/test_air2v3d.cpp)
target_link_libraries(test_air2v3d PRIVATE air2v3d)
add_test(NAME air2v3d_suite COMMAND test_air2v3d)

# Adreno A690 backend (ir3, offline): docs/superpowers/specs/2026-12-20-q8b-air-ir3-offline-compiler-design.md.
# Off by default; the V3D targets above do not change with it.
option(AIR2V3D_WITH_IR3 "Build the air2ir3 offline compiler (Mesa ir3, FD690)" OFF)
if(AIR2V3D_WITH_IR3)
    execute_process(COMMAND git -C ${MESA_SRC_DIR} rev-parse --short=11 HEAD
                    OUTPUT_VARIABLE AIR2IR3_MESA_PIN OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT AIR2IR3_MESA_PIN STREQUAL "8deb2050a62")
        message(FATAL_ERROR "air2ir3 needs Mesa 8deb2050a62 (build_mesa_pin.sh); ${MESA_SRC_DIR} is at '${AIR2IR3_MESA_PIN}'")
    endif()
    set(IR3_INCLUDE_DIRS
        ${MESA_SRC_DIR}/src/freedreno
        ${MESA_BUILD_DIR}/src/freedreno
        ${MESA_SRC_DIR}/src/freedreno/common
        ${MESA_BUILD_DIR}/src/freedreno/common
        ${MESA_SRC_DIR}/src/freedreno/ir3
        ${MESA_BUILD_DIR}/src/freedreno/ir3
        ${MESA_SRC_DIR}/src/freedreno/isa
        ${MESA_BUILD_DIR}/src/freedreno/isa
        ${MESA_SRC_DIR}/src/freedreno/registers
        ${MESA_BUILD_DIR}/src/freedreno/registers
        ${MESA_BUILD_DIR}/src/freedreno/registers/adreno
    )
    set(IR3_ARCHIVES
        ${MESA_BUILD_DIR}/src/freedreno/ir3/libfreedreno_ir3.a
        ${MESA_BUILD_DIR}/src/freedreno/isa/libir3encode.a
        ${MESA_BUILD_DIR}/src/freedreno/isa/libir3decode.a
        ${MESA_BUILD_DIR}/src/compiler/isaspec/libisaspec.a
        ${MESA_BUILD_DIR}/src/freedreno/common/libfreedreno_common.a
        ${MESA_BUILD_DIR}/src/compiler/nir/libnir.a
        ${MESA_BUILD_DIR}/src/compiler/libcompiler.a
        ${MESA_BUILD_DIR}/src/util/libmesa_util.a
        ${MESA_BUILD_DIR}/src/util/libmesa_util_simd.a
        ${MESA_BUILD_DIR}/src/c11/impl/libmesa_util_c11.a
        ${MESA_BUILD_DIR}/src/util/blake3/libblake3.a
    )
    add_executable(air2ir3 src/main_ir3.cpp src/ir3_backend.cpp src/air_module.cpp src/air_to_nir.cpp)
    target_include_directories(air2ir3 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_include_directories(air2ir3 SYSTEM PRIVATE ${MESA_INCLUDE_DIRS} ${IR3_INCLUDE_DIRS})
    get_target_property(AIR2V3D_DEFS air2v3d COMPILE_DEFINITIONS)
    get_target_property(AIR2V3D_OPTS air2v3d COMPILE_OPTIONS)
    target_compile_definitions(air2ir3 PRIVATE ${AIR2V3D_DEFS} AIR2IR3_MESA_PIN="${AIR2IR3_MESA_PIN}")
    target_compile_options(air2ir3 PRIVATE ${AIR2V3D_OPTS})
    target_link_libraries(air2ir3 PRIVATE ${IR3_ARCHIVES} ${LLVM_LDFLAGS_LIST} ${ZSTD_LIBRARY} z m pthread dl)
endif()
