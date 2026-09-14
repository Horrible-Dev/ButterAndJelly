// SPDX-License-Identifier: GPL-2.0-or-later

// MP3 to PCM. Jellyfin is asked for MP3 because every console here decodes it
// and none of them decode AAC.

#pragma once

#include "core/features.h"

// MediaCodec on Android, libavcodec where it can decode more than MP3, mpg123
// where it is packaged, minimp3 on the consoles that have neither. Exactly one
// is compiled.
#if defined(__ANDROID__)
  #define BJ_AUDIO_MEDIACODEC 1
  #define BJ_AUDIO_FFMPEG     0
  #define BJ_AUDIO_MPG123     0
#elif BJ_AUDIO_AAC
  #define BJ_AUDIO_MEDIACODEC 0
  #define BJ_AUDIO_FFMPEG     1
  #define BJ_AUDIO_MPG123     0
#elif defined(_XBOX)
  #define BJ_AUDIO_MEDIACODEC 0
  #define BJ_AUDIO_FFMPEG     0
  #define BJ_AUDIO_MPG123     0
#else
  #define BJ_AUDIO_MEDIACODEC 0
  #define BJ_AUDIO_FFMPEG     0
  #define BJ_AUDIO_MPG123     1
#endif

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Mp3Decoder {
public:
    // Receives interleaved signed 16-bit samples.
    using PcmFn = std::function<void(const uint8_t* pcm, size_t bytes)>;

    Mp3Decoder() = default;
    ~Mp3Decoder();

    Mp3Decoder(const Mp3Decoder&) = delete;
    Mp3Decoder& operator=(const Mp3Decoder&) = delete;

    // streamType is the MPEG-TS value from the demuxer: 0x03/0x04 for MP3,
    // 0x0F for AAC. Zero means "whatever this build decodes by default".
    bool open(std::string& error) { return open(0, error); }
    bool open(int streamType, std::string& error);
    void close();

    // Feeds compressed bytes, which need not be frame aligned. Decoded audio
    // comes out through the callback, and may be nothing if the decoder is
    // still assembling a frame.
    bool decode(const uint8_t* data, size_t length, const PcmFn& onPcm);

    // Valid once the first frame has been decoded; zero before that, since
    // the format is read from the stream rather than assumed.
    int sampleRate() const { return sampleRate_; }
    int channels() const { return channels_; }
    bool formatKnown() const { return sampleRate_ > 0; }

private:
#if BJ_AUDIO_MEDIACODEC
    // MediaCodec is configured from the first frame header rather than up
    // front, because the stream is what says how many channels there are.
    bool start(int sampleRate, int channels, int objectType, int rateIndex);
    void drain(const PcmFn& onPcm);
    // A tag at the head of the file, counted down across reads.
    size_t skipBytes_     = 0;
    bool   taggedChecked_ = false;
    bool   complained_    = false;
#endif

    // A plain member, not a thread_local static. elf2rpl cannot process the
    // TLS relocations that thread_local generates and fails the whole link
    // with "Unsupported relocation type 72", so thread-local storage is off
    // the table on this target.
    std::vector<uint8_t> scratch_;

    // mpg123_handle on one implementation, an mp3dec_t on the other. Opaque
    // here so this header needs neither library's own.
    void* handle_ = nullptr;
    int   streamType_ = 0;
    int   sampleRate_ = 0;
    int   channels_   = 0;
};
