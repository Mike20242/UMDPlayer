find_package(PkgConfig QUIET)
if(NOT PkgConfig_FOUND)
    message(STATUS "psprecomp-umdplayer skipped: pkg-config not found")
    return()
endif()

pkg_check_modules(SDL3      QUIET sdl3)
pkg_check_modules(AVCODEC   QUIET libavcodec)
pkg_check_modules(AVUTIL    QUIET libavutil)
pkg_check_modules(SWSCALE   QUIET libswscale)
pkg_check_modules(SWRESMP   QUIET libswresample)
pkg_check_modules(FREETYPE  QUIET freetype2)
pkg_check_modules(FONTCONF  QUIET fontconfig)

if(NOT (SDL3_FOUND AND AVCODEC_FOUND AND AVUTIL_FOUND AND SWSCALE_FOUND AND
        SWRESMP_FOUND AND FREETYPE_FOUND AND FONTCONF_FOUND))
    message(STATUS "psprecomp-umdplayer skipped: missing SDL3, FFmpeg, FreeType2, or Fontconfig")
    return()
endif()

find_package(Threads REQUIRED)

add_executable(psprecomp-umdplayer
    main.c
    font_util.c
)

target_include_directories(psprecomp-umdplayer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${SDL3_INCLUDE_DIRS}
    ${AVCODEC_INCLUDE_DIRS}
    ${AVUTIL_INCLUDE_DIRS}
    ${SWSCALE_INCLUDE_DIRS}
    ${SWRESMP_INCLUDE_DIRS}
    ${FREETYPE_INCLUDE_DIRS}
    ${FONTCONF_INCLUDE_DIRS}
)

target_link_directories(psprecomp-umdplayer PRIVATE
    ${SDL3_LIBRARY_DIRS}
    ${AVCODEC_LIBRARY_DIRS}
    ${AVUTIL_LIBRARY_DIRS}
    ${SWSCALE_LIBRARY_DIRS}
    ${SWRESMP_LIBRARY_DIRS}
    ${FREETYPE_LIBRARY_DIRS}
    ${FONTCONF_LIBRARY_DIRS}
)

target_link_libraries(psprecomp-umdplayer PRIVATE
    psprecomp
    Threads::Threads
    ${SDL3_LIBRARIES}
    ${AVCODEC_LIBRARIES}
    ${AVUTIL_LIBRARIES}
    ${SWSCALE_LIBRARIES}
    ${SWRESMP_LIBRARIES}
    ${FREETYPE_LIBRARIES}
    ${FONTCONF_LIBRARIES}
    m
)

target_compile_options(psprecomp-umdplayer PRIVATE -Wall -Wextra -Wno-unused-parameter)
