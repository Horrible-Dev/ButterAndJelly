// SPDX-License-Identifier: GPL-2.0-or-later

// What this build offers. macOS is the whole client; a console turns off
// what its hardware cannot do.

#pragma once

// Audio codecs to ask the server for, in preference order.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_AUDIO_CODECS "mp3"
  #define BJ_AUDIO_AAC 0
#elif defined(__WIIU__)
  // devkitPro ships no AAC decoder for this target.
  #define BJ_AUDIO_CODECS "mp3"
  #define BJ_AUDIO_AAC 0
#elif defined(_XENON)
  // libavcodec 54: decode_audio4 rather than send_packet, and no
  // AVChannelLayout, so AAC needs a decoder written against that API.
  #define BJ_AUDIO_CODECS "mp3"
  #define BJ_AUDIO_AAC 0
#else
  #define BJ_AUDIO_CODECS "aac,mp3"
  #define BJ_AUDIO_AAC 1
#endif

inline constexpr const char* kAudioCodecs = BJ_AUDIO_CODECS;

// Containers a music track can arrive in untouched. Elementary streams
// only: these decoders find frame boundaries themselves and parse no
// container. Not "aac", which the server reads as AAC in an MP4 wrapper,
// with no ADTS headers to find.
#define BJ_AUDIO_CONTAINERS "mp3"

// The player only demuxes MPEG-TS; anything else goes through the server.
#define BJ_DIRECT_PLAY_CONTAINERS "ts"

// What to tell the server this build decodes. Getting it wrong is the
// difference between the server copying a stream and re-encoding it.
#if defined(_XBOX) || defined(__WIIU__)
  #define BJ_VIDEO_HEVC   0
  #define BJ_VIDEO_CODECS "h264"
#else
  #define BJ_VIDEO_HEVC   1
  #define BJ_VIDEO_CODECS "h264,hevc"
#endif

// The original Xbox targets a stock 64MB machine: roughly 8MB of decoded
// frames, 2MB of artwork, and what the textures and the XDK take.

#if defined(_XBOX) && !defined(_XENON)
  #define BJ_MAX_VIDEO_HEIGHT   480
  // Without a width cap a wide source comes back as 884x480.
  #define BJ_MAX_VIDEO_WIDTH    640
  #define BJ_MAX_FRAMERATE      30
  #define BJ_SUBTITLES          1
  #define BJ_CAST_ARTWORK       0
  #define BJ_CHAPTER_ARTWORK    0
  #define BJ_TRICKPLAY          0
  #define BJ_MAX_GRID_COLUMNS   4
  #define BJ_REQUEST_LIST       12
  // 154 pads to a 256x256 texture. 342 would pad to 512x1024, which is 2MB
  // of a 64MB machine for one poster.
  #define BJ_POSTER_WIDTH       154
  // A tile drawn at 207x310 pads to a 512KB texture; capped, 128KB.
  #define BJ_ART_MAX_WIDTH      128
  #define BJ_ART_TEXTURES       16
  #define BJ_ART_IN_FLIGHT      2
  #define BJ_FRAME_QUEUE_MB     8
#elif defined(_XENON)
  #define BJ_MAX_VIDEO_HEIGHT   720
  #define BJ_MAX_VIDEO_WIDTH    0
  #define BJ_MAX_FRAMERATE      0
  #define BJ_SUBTITLES          1
  #define BJ_CAST_ARTWORK       1
  #define BJ_CHAPTER_ARTWORK    0
  #define BJ_TRICKPLAY          0
  #define BJ_MAX_GRID_COLUMNS   5
  #define BJ_REQUEST_LIST       20
  #define BJ_POSTER_WIDTH       342
  #define BJ_ART_MAX_WIDTH      0
  #define BJ_ART_TEXTURES       96
  #define BJ_ART_IN_FLIGHT      3
  #define BJ_FRAME_QUEUE_MB     20
#elif defined(__WIIU__)
  #define BJ_MAX_VIDEO_HEIGHT   720
  #define BJ_MAX_VIDEO_WIDTH    0
  #define BJ_MAX_FRAMERATE      0
  #define BJ_SUBTITLES          1
  #define BJ_CAST_ARTWORK       1
  #define BJ_CHAPTER_ARTWORK    0
  #define BJ_TRICKPLAY          0
  #define BJ_MAX_GRID_COLUMNS   5
  #define BJ_REQUEST_LIST       20
  #define BJ_POSTER_WIDTH       342
  #define BJ_ART_MAX_WIDTH      0
  #define BJ_ART_TEXTURES       96
  #define BJ_ART_IN_FLIGHT      3
  #define BJ_FRAME_QUEUE_MB     20
#else
  #define BJ_MAX_VIDEO_HEIGHT   1080
  #define BJ_MAX_VIDEO_WIDTH    0
  #define BJ_MAX_FRAMERATE      0
  #define BJ_SUBTITLES          1
  #define BJ_CAST_ARTWORK       1
  #define BJ_CHAPTER_ARTWORK    1
  #define BJ_TRICKPLAY          1
  #define BJ_MAX_GRID_COLUMNS   8
  #define BJ_REQUEST_LIST       30
  #define BJ_POSTER_WIDTH       500
  #define BJ_ART_MAX_WIDTH      0
  #define BJ_ART_TEXTURES       512
  #define BJ_ART_IN_FLIGHT      4
  #define BJ_FRAME_QUEUE_MB     20
#endif

// The most to ask a server for, in bits per second. A ceiling where there
// need not be one makes the server re-encode what would have remuxed.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_MAX_BITRATE 2500000
#elif defined(_XENON)
  #define BJ_MAX_BITRATE 5000000
#elif defined(__WIIU__)
  #define BJ_MAX_BITRATE 5000000
#else
  #define BJ_MAX_BITRATE 0        // no ceiling
#endif

// Only the original Xbox has no TLS library behind it.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_HAS_TLS 0
#else
  #define BJ_HAS_TLS 1
#endif

// Whether the screen has more than one mode to it. The original Xbox takes
// its from the dashboard, and a composite set and a component one want
// different answers.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_VIDEO_MODES 1
  // The tallest mode this machine will actually run. A 1920x1080 front
  // buffer is over 8MB of a stock 64MB console, doubled, before a frame
  // queue or a poster. 1080i is not offered rather than offered and
  // quietly swapped for something else.
  #define BJ_VIDEO_MODE_MAX_H 720
#else
  #define BJ_VIDEO_MODES 0
  #define BJ_VIDEO_MODE_MAX_H 0      // no ceiling
#endif

// Whether there is somewhere to send a link.
#if defined(__ANDROID__) || defined(__APPLE__)
  #define BJ_HAS_BROWSER 1
#else
  #define BJ_HAS_BROWSER 0
#endif

// Whether there is a clipboard. The console SDL builds do not export the
// calls at all, so this is decided at compile time.
#if defined(_XBOX) || defined(__WIIU__)
  #define BJ_HAS_CLIPBOARD 0
#else
  #define BJ_HAS_CLIPBOARD 1
#endif

// Whether this machine can say where a title is streaming and send the
// viewer there. Needs a link target and apps to hand it to.
#if defined(__ANDROID__) || defined(__APPLE__)
  #define BJ_HAS_SERVICES 1
#else
  #define BJ_HAS_SERVICES 0
#endif

// Held in the hand: no buttons of its own, a screen measured in inches, and
// a keyboard behind a system call.
#if defined(__ANDROID__)
  #define BJ_HANDHELD 1
#else
  #define BJ_HANDHELD 0
#endif

// The Quality setting's starting point, not a ceiling.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_DEFAULT_PLAYBACK_HEIGHT 480
#elif defined(_XENON)
  #define BJ_DEFAULT_PLAYBACK_HEIGHT 720
#elif defined(__WIIU__)
  // 720p does not fit the frame budget once color conversion runs on the CPU.
  #define BJ_DEFAULT_PLAYBACK_HEIGHT 480
#else
  #define BJ_DEFAULT_PLAYBACK_HEIGHT 0
#endif

// What the decoder reserves working memory for.
#if defined(_XBOX) || defined(__WIIU__)
  #define BJ_DECODE_MAX_WIDTH   1920
  #define BJ_DECODE_MAX_HEIGHT  1080
#else
  #define BJ_DECODE_MAX_WIDTH   3840
  #define BJ_DECODE_MAX_HEIGHT  2160
#endif

// Formats the server can hand over as a file rather than burn in.
#define BJ_SUBTITLE_FORMATS "vtt,srt,subrip,ass,ssa"
