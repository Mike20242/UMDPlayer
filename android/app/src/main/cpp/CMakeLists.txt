cmake_minimum_required(VERSION 3.16)
project(umdplayer_jni C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(PSPRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(ANDROID_ROOT   "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")

# Build pure-Rust PSP-inspired modules (no_std, zero external crates):
#   lib.rs -> psp_compat.rs + umd_splash.rs + umd_easter_egg.rs
find_program(RUSTC_BIN rustc HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)
if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(RUST_TARGET "aarch64-linux-android")
elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
    set(RUST_TARGET "armv7-linux-androideabi")
elseif(ANDROID_ABI STREQUAL "x86_64")
    set(RUST_TARGET "x86_64-linux-android")
else()
    message(FATAL_ERROR "Unsupported ANDROID_ABI for Rust modules: ${ANDROID_ABI}")
endif()

set(UMD_RUST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../rust")
set(UMD_RUST_LIB "${CMAKE_CURRENT_BINARY_DIR}/libumd_rust.a")
set(UMD_RUST_SRCS
    "${UMD_RUST_DIR}/lib.rs"
    "${UMD_RUST_DIR}/psp_compat.rs"
    "${UMD_RUST_DIR}/umd_splash.rs"
    "${UMD_RUST_DIR}/umd_easter_egg.rs"
    "${UMD_RUST_DIR}/umd_credits.rs"
)

add_custom_command(
    OUTPUT "${UMD_RUST_LIB}"
    COMMAND "${RUSTC_BIN}"
        --edition=2024
        --target "${RUST_TARGET}"
        --crate-type staticlib
        --crate-name umd_rust
        -C opt-level=3
        -C panic=abort
        -C lto=yes
        "${UMD_RUST_DIR}/lib.rs"
        -o "${UMD_RUST_LIB}"
    DEPENDS ${UMD_RUST_SRCS}
    COMMENT "Compiling Rust-PSP modules (${RUST_TARGET})"
    VERBATIM
)
add_custom_target(umd_rust_build DEPENDS "${UMD_RUST_LIB}")

add_library(umd_rust STATIC IMPORTED)
set_target_properties(umd_rust PROPERTIES
    IMPORTED_LOCATION "${UMD_RUST_LIB}"
)

add_library(avcodec_atrac3p SHARED IMPORTED)
set_target_properties(avcodec_atrac3p PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}/libavcodec_atrac3p.so"
)

add_library(umdplayer_jni SHARED
    umdplayer_jni.c
    "${PSPRECOMP_ROOT}/src/umd_video.c"
)
add_dependencies(umdplayer_jni umd_rust_build)

target_include_directories(umdplayer_jni PRIVATE
    "${PSPRECOMP_ROOT}/include"
    "${ANDROID_ROOT}/third_party/ffmpeg-include"
)

target_compile_options(umdplayer_jni PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
target_link_options(umdplayer_jni PRIVATE "-Wl,-z,max-page-size=16384" "-Wl,--gc-sections")

target_link_libraries(umdplayer_jni
    umd_rust
    avcodec_atrac3p
    jnigraphics
    android
    log
    m
)
