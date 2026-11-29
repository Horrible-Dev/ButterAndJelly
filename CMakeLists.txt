# Butter and Jelly, the CMake half of the build. Both Xboxes use makefiles.
#
#   host     cmake -B build -G Ninja
#   Wii U    cmake -B build-wiiu -G Ninja \
#              -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/WiiU.cmake
#   Android  driven by Gradle from android/, which drives this through the NDK
#
# NINTENDO_WIIU comes from the devkitPro toolchain and ANDROID from the NDK's.
# Those two decide which platform layer is compiled.
#
# Android links nothing from the system: SDL2, curl and mbedTLS are all built
# from third_party here, because an APK has to carry its own.

cmake_minimum_required(VERSION 3.16)
project(butterandjelly VERSION 0.1.3 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ---------------------------------------------------------------- third party

add_library(cjson STATIC third_party/cJSON/cJSON.c)
target_include_directories(cjson PUBLIC third_party/cJSON)

if(ANDROID)
    # Android 15 runs on 16KB pages, and a library linked for 4KB will not
    # load there. Set before anything is added so SDL2 and curl get it too.
    add_link_options(-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384)

    set(SDL_SHARED ON  CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST   OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/SDL2-android EXCLUDE_FROM_ALL)

    set(ENABLE_PROGRAMS      OFF CACHE BOOL "" FORCE)
    set(ENABLE_TESTING       OFF CACHE BOOL "" FORCE)
    set(MBEDTLS_AS_SUBPROJECT ON  CACHE BOOL "" FORCE)
    # Before either library is added, because both compile against these
    # structures and the setting changes their layout. See the header.
    add_compile_definitions(
        MBEDTLS_USER_CONFIG_FILE="${CMAKE_SOURCE_DIR}/third_party/bj-mbedtls-config.h")
    add_subdirectory(third_party/mbedtls EXCLUDE_FROM_ALL)

    # curl finds mbedTLS through these rather than a system pkg-config.
    set(CURL_USE_MBEDTLS   ON  CACHE BOOL "" FORCE)
    set(CURL_USE_OPENSSL   OFF CACHE BOOL "" FORCE)
    set(CURL_USE_LIBPSL    OFF CACHE BOOL "" FORCE)
    set(USE_LIBIDN2        OFF CACHE BOOL "" FORCE)
    set(CURL_ZLIB          OFF CACHE STRING "" FORCE)
    set(CURL_BROTLI        OFF CACHE BOOL "" FORCE)
    set(CURL_ZSTD          OFF CACHE BOOL "" FORCE)
    set(BUILD_CURL_EXE     OFF CACHE BOOL "" FORCE)
    # curl would otherwise try to export a package that names mbedTLS targets
    # this build never installs.
    set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES     OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING      OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS  OFF CACHE BOOL "" FORCE)
    set(BUILD_STATIC_LIBS  ON  CACHE BOOL "" FORCE)
    set(ENABLE_CURL_MANUAL   OFF CACHE BOOL "" FORCE)
    set(BUILD_LIBCURL_DOCS   OFF CACHE BOOL "" FORCE)
    set(BUILD_MISC_DOCS      OFF CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAP  ON  CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAPS ON  CACHE BOOL "" FORCE)
    set(CURL_CA_BUNDLE "none" CACHE STRING "" FORCE)
    set(CURL_CA_PATH   "none" CACHE STRING "" FORCE)
    set(MBEDTLS_INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/third_party/mbedtls/include"
        CACHE PATH "" FORCE)
    set(MBEDTLS_LIBRARY     mbedtls    CACHE STRING "" FORCE)
    set(MBEDX509_LIBRARY    mbedx509   CACHE STRING "" FORCE)
    set(MBEDCRYPTO_LIBRARY  mbedcrypto CACHE STRING "" FORCE)
    add_subdirectory(third_party/curl EXCLUDE_FROM_ALL)
endif()

# ------------------------------------------------------------ source lists

# One `NAME := a \ b \ c` list out of mk/sources.mk.
function(bj_sources name out)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/mk/sources.mk" _text)
    string(REGEX REPLACE "#[^\n]*" "" _text "${_text}")
    string(REGEX REPLACE "\\\\[ \t]*\r?\n" " " _text "${_text}")
    if(NOT _text MATCHES "${name}[ \t]*:=([^\n]*)")
        message(FATAL_ERROR "mk/sources.mk names no ${name}")
    endif()
    string(STRIP "${CMAKE_MATCH_1}" _list)
    string(REGEX REPLACE "[ \t]+" ";" _list "${_list}")
    set(${out} "${_list}" PARENT_SCOPE)
endfunction()

# --------------------------------------------------------------------- core

bj_sources(BJ_CORE CORE_SOURCES)
bj_sources(BJ_SDL_MEDIA _sdl_media)
bj_sources(BJ_AUDIO_EXTRA _audio_extra)

if(NINTENDO_WIIU)
    bj_sources(BJ_WIIU _platform)
elseif(ANDROID)
    bj_sources(BJ_ANDROID _platform)
else()
    bj_sources(BJ_DESKTOP _platform)
endif()
list(APPEND CORE_SOURCES ${_platform} ${_audio_extra})

add_library(bjcore STATIC ${CORE_SOURCES})
target_include_directories(bjcore PUBLIC src)
target_link_libraries(bjcore PUBLIC cjson)

if(NOT ANDROID)
    # MP3 decoding, the same library on the Wii U and the desktop.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MPG123 REQUIRED libmpg123)
    target_include_directories(bjcore PUBLIC ${MPG123_INCLUDE_DIRS})
    target_link_libraries(bjcore PUBLIC ${MPG123_LINK_LIBRARIES})
endif()

if(NINTENDO_WIIU)
    # devkitPro ships plain .pc files for these; pkg-config is the supported
    # way to pick up the right link order for curl and its TLS backend.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CURL REQUIRED libcurl)
    target_include_directories(bjcore PUBLIC ${CURL_INCLUDE_DIRS})
    target_link_libraries(bjcore PUBLIC ${CURL_LINK_LIBRARIES} wut)
    target_compile_definitions(bjcore PUBLIC __WIIU__)
elseif(ANDROID)
    target_link_libraries(bjcore PUBLIC CURL::libcurl SDL2::SDL2
        mediandk android log)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(bjcore PUBLIC CURL::libcurl)

    # Host-only: stands in for the console's hardware decoder so the video
    # pipeline can be exercised without a Wii U attached.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED libavcodec libavutil)
    target_include_directories(bjcore PUBLIC ${FFMPEG_INCLUDE_DIRS})
    target_link_libraries(bjcore PUBLIC ${FFMPEG_LINK_LIBRARIES})
endif()

if(NOT ANDROID)
    # SDL provides the audio device everywhere, so the core needs its headers.
    # Linking happens with the executables.
    pkg_check_modules(SDL2_FOR_CORE REQUIRED sdl2)
    target_include_directories(bjcore PUBLIC ${SDL2_FOR_CORE_INCLUDE_DIRS})
    target_link_libraries(bjcore PUBLIC ${SDL2_FOR_CORE_LINK_LIBRARIES})
endif()

find_package(Threads REQUIRED)
target_link_libraries(bjcore PUBLIC Threads::Threads)

# --------------------------------------------------------------- SDL2 app

bj_sources(BJ_APP APP_SOURCES)
list(APPEND APP_SOURCES ${_sdl_media})

if(ANDROID)
    # SDLActivity dlopens libmain.so and calls SDL_main, so the app is a
    # shared library rather than an executable, and the name is not ours.
    add_library(main SHARED ${APP_SOURCES})
    target_include_directories(main PRIVATE third_party/stb)
    target_link_libraries(main PRIVATE bjcore SDL2::SDL2 SDL2::SDL2main)
    return()
endif()

# pkg-config is the one discovery mechanism the remaining targets agree on:
# Homebrew ships .pc files, and so does every devkitPro portlib.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2       REQUIRED sdl2)
pkg_check_modules(SDL2_IMAGE REQUIRED SDL2_image)
pkg_check_modules(SDL2_TTF   REQUIRED SDL2_ttf)

add_executable(butterandjelly ${APP_SOURCES})
target_link_libraries(butterandjelly PRIVATE bjcore)
target_include_directories(butterandjelly PRIVATE
    ${SDL2_INCLUDE_DIRS} ${SDL2_IMAGE_INCLUDE_DIRS} ${SDL2_TTF_INCLUDE_DIRS})
target_compile_options(butterandjelly PRIVATE ${SDL2_CFLAGS_OTHER})

if(NINTENDO_WIIU)
    # devkitPro's SDL2_ttf.pc says Requires.private twice, and the second,
    # freetype alone, wins under some pkg-configs. SDL_ttf shapes text with
    # harfbuzz all the same, so it is named here rather than left to that.
    pkg_check_modules(HARFBUZZ REQUIRED harfbuzz)

    # Static portlibs: the link order below is what wut expects.
    target_link_libraries(butterandjelly PRIVATE
        ${SDL2_TTF_LINK_LIBRARIES}
        ${HARFBUZZ_LINK_LIBRARIES}
        ${SDL2_IMAGE_LINK_LIBRARIES}
        ${SDL2_LINK_LIBRARIES})

    wut_create_rpx(butterandjelly)

    # Bundle assets into the .wuhb so nothing has to be copied by hand.
    wut_create_wuhb(butterandjelly
        NAME       "WiiU Butter and Jelly"
        SHORTNAME  "WiiU Butter and Jelly"
        AUTHOR     "MrMilenko"
        CONTENT    "${CMAKE_SOURCE_DIR}/assets"
        ICON       "${CMAKE_SOURCE_DIR}/assets/icons/wiiu-icon.png"
        TVSPLASH   "${CMAKE_SOURCE_DIR}/assets/icons/wiiu-tv.png"
        DRCSPLASH  "${CMAKE_SOURCE_DIR}/assets/icons/wiiu-drc.png"
    )
else()
    target_link_libraries(butterandjelly PRIVATE
        ${SDL2_LINK_LIBRARIES}
        ${SDL2_IMAGE_LINK_LIBRARIES}
        ${SDL2_TTF_LINK_LIBRARIES})
endif()
