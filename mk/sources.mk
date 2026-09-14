# Every source file in the project, named once. Read by CMakeLists.txt,
# Makefile.xbox and Makefile.xenon alike.
#
# BJ_CORE and BJ_APP are what every target compiles, split the way CMake
# builds them. A backend that guards its whole body on a feature macro
# belongs there too: it compiles to nothing where the feature is off.
# Only implementations that collide at link get a list of their own.

BJ_CORE := \
    src/core/thread.cpp \
    src/core/log.cpp \
    src/core/json.cpp \
    src/core/settings.cpp \
    src/core/profile.cpp \
    src/core/secret_store.cpp \
    src/core/discovery.cpp \
    src/core/jellyfin.cpp \
    src/core/seerr.cpp \
    src/core/watch.cpp \
    src/core/hls.cpp \
    src/core/ts_demux.cpp \
    src/core/video_frame.cpp \
    src/core/player.cpp \
    src/core/audio_output.cpp \
    src/core/audio_decoder_minimp3.cpp

BJ_APP := \
    src/main.cpp \
    src/core/worker.cpp \
    src/ui/app.cpp \
    src/ui/render.cpp \
    src/ui/art_cache.cpp \
    src/ui/input_hint.cpp \
    src/ui/image_load_stb.cpp \
    src/ui/text_font_stb.cpp

# Picture and text through SDL's own libraries. Both guard on a feature
# macro, so naming them costs nothing where there is no SDL_image or
# SDL_ttf to link against.
BJ_SDL_MEDIA := \
    src/ui/image_load_sdl.cpp \
    src/ui/text_font_ttf.cpp

# Decoders that guard themselves the same way.
BJ_AUDIO_EXTRA := \
    src/core/audio_decoder_mpg123.cpp \
    src/core/audio_decoder_ffmpeg.cpp

# ---------------------------------------------------------------- platforms
#
# One of each, and they collide if two are named at once: every one of these
# defines the same handful of symbols.

BJ_DESKTOP := \
    src/platform/desktop/platform_desktop.cpp \
    src/platform/desktop/video_decoder_ffmpeg.cpp \
    src/platform/http_curl.cpp

BJ_ANDROID := \
    src/platform/desktop/platform_desktop.cpp \
    src/platform/android/video_decoder_mediacodec.cpp \
    src/platform/android/audio_decoder_mediacodec.cpp \
    src/platform/http_curl.cpp

BJ_WIIU := \
    src/platform/wiiu/platform_wiiu.cpp \
    src/platform/wiiu/video_decoder_h264dec.cpp \
    src/platform/wiiu/gx2_video.cpp \
    src/platform/http_curl.cpp

BJ_XBOX := \
    src/platform/xbox/platform_xbox.cpp \
    src/platform/video_decoder_ffmpeg1.cpp \
    src/platform/http_sockets.cpp

BJ_XENON := \
    src/platform/xenon/platform_xenon.cpp \
    src/platform/xenon/oxdk360_shim.c \
    src/platform/video_decoder_ffmpeg1.cpp \
    src/platform/http_sockets.cpp

# Vendored, and built straight into the Makefile targets. CMake compiles it
# as a library of its own instead, so it is not in BJ_CORE.
BJ_THIRD_PARTY := \
    third_party/cJSON/cJSON.c
