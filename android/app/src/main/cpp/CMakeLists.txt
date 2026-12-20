cmake_minimum_required(VERSION 3.16)
project(umdplayer_jni C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(PSPRECOMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(ANDROID_ROOT   "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")

add_library(avcodec_atrac3p SHARED IMPORTED)
set_target_properties(avcodec_atrac3p PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}/libavcodec_atrac3p.so"
)

add_library(umdplayer_jni SHARED
    umdplayer_jni.c
    "${PSPRECOMP_ROOT}/src/umd_video.c"
)

target_include_directories(umdplayer_jni PRIVATE
    "${PSPRECOMP_ROOT}/include"
    "${ANDROID_ROOT}/third_party/ffmpeg-include"
)

target_compile_options(umdplayer_jni PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
target_link_options(umdplayer_jni PRIVATE "-Wl,-z,max-page-size=16384")

target_link_libraries(umdplayer_jni
    avcodec_atrac3p
    android
    log
    m
)
