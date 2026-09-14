// SPDX-License-Identifier: GPL-2.0-or-later

// AAC and MP3 through MediaCodec, so the phone decodes audio the same way it
// decodes video and no second library ships in the APK.
//
// MediaCodec wants whole access units, and the network hands over whatever
// sized pieces it likes, so the frame headers are parsed here to find the
// boundaries before anything is queued.

#include "core/audio_decoder.h"

#if BJ_AUDIO_MEDIACODEC

#include "core/log.h"
#include "core/ts_demux.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

constexpr int64_t kDequeueTimeoutUs = 5000;

// Beyond this the stream is not what it claimed to be, and the scratch is
// dropped rather than grown without limit.
constexpr size_t kScratchLimit = 64 * 1024;

const int kAdtsRates[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                           22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 0 };
const int kMpegRates[4][3] = {
    { 11025, 12000,  8000 },   // MPEG 2.5
    {     0,     0,     0 },
    { 22050, 24000, 16000 },   // MPEG 2
    { 44100, 48000, 32000 },   // MPEG 1
};
const int kMpegBitrates[2][15] = {
    // MPEG 1 layer III
    { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
    // MPEG 2 and 2.5 layer III
    { 0,  8, 16, 24, 32, 40, 48, 56,  64,  80,  96, 112, 128, 144, 160 },
};

// An MP3 file opens with an ID3v2 tag, and one carrying cover art runs to
// tens of kilobytes of JPEG. Scanning it for a sync word finds false ones and
// never reaches the audio, which is what filled the scratch and dropped it.
// The size is four seven bit bytes, so the encoder can never write a 0xFF.
size_t Id3Length(const uint8_t* data, size_t length)
{
    if (length < 10) return 0;
    if (data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    if ((data[6] | data[7] | data[8] | data[9]) & 0x80) return 0;

    size_t size = ((size_t)data[6] << 21) | ((size_t)data[7] << 14) |
                  ((size_t)data[8] << 7)  |  (size_t)data[9];
    size += 10;
    if (data[5] & 0x10) size += 10;   // a footer, when the flag says so
    return size;
}

struct Frame {
    size_t offset = 0;      // where the frame starts, header included
    size_t header = 0;      // how much of it is header
    size_t length = 0;      // the whole frame, header included
    int    rate   = 0;
    int    channels = 0;
    int    rateIndex  = 0;  // for the codec config, which wants the index
    int    objectType = 0;
};

// An ADTS header is seven bytes, or nine when it carries a CRC, and holds the
// length of the frame behind it.
bool NextAdts(const uint8_t* data, size_t length, Frame* frame)
{
    for (size_t i = 0; i + 7 <= length; ++i) {
        if (data[i] != 0xff || (data[i + 1] & 0xf6) != 0xf0) continue;

        const size_t size = ((size_t)(data[i + 3] & 0x03) << 11) |
                            ((size_t)data[i + 4] << 3) |
                            ((size_t)data[i + 5] >> 5);
        const size_t header = (data[i + 1] & 0x01) ? 7 : 9;
        if (size <= header) continue;
        if (i + size > length) return false;   // the rest has not arrived

        frame->offset   = i;
        frame->header   = header;
        frame->length   = size;
        frame->rateIndex = (data[i + 2] >> 2) & 0x0f;
        frame->rate      = kAdtsRates[frame->rateIndex];
        frame->channels  = ((data[i + 2] & 0x01) << 2) | (data[i + 3] >> 6);
        if (frame->channels == 7) frame->channels = 8;
        // ADTS numbers the profiles from zero and the config from one.
        frame->objectType = ((data[i + 2] >> 6) & 0x03) + 1;
        return frame->rate > 0 && frame->channels > 0;
    }
    return false;
}

bool NextMpeg(const uint8_t* data, size_t length, Frame* frame)
{
    for (size_t i = 0; i + 4 <= length; ++i) {
        if (data[i] != 0xff || (data[i + 1] & 0xe0) != 0xe0) continue;

        const int version = (data[i + 1] >> 3) & 0x03;
        const int layer   = (data[i + 1] >> 1) & 0x03;
        const int bitrateIndex = data[i + 2] >> 4;
        const int rateIndex    = (data[i + 2] >> 2) & 0x03;
        const int padding      = (data[i + 2] >> 1) & 0x01;
        const int mode         = data[i + 3] >> 6;

        if (version == 1 || layer != 1) continue;     // layer III only
        if (bitrateIndex == 0 || bitrateIndex == 15) continue;
        if (rateIndex == 3) continue;

        const int rate    = kMpegRates[version][rateIndex];
        const int bitrate = kMpegBitrates[version == 3 ? 0 : 1][bitrateIndex];
        if (rate == 0 || bitrate == 0) continue;

        // 1152 samples a frame on MPEG 1, 576 on the half rate versions.
        const int samples = version == 3 ? 144 : 72;
        const size_t size = (size_t)(samples * bitrate * 1000 / rate + padding);
        if (size < 4) continue;
        if (i + size > length) return false;

        frame->offset   = i;
        frame->header   = 0;    // MPEG frames are fed whole
        frame->length   = size;
        frame->rate     = rate;
        frame->channels = mode == 3 ? 1 : 2;
        return true;
    }
    return false;
}

}  // namespace

Mp3Decoder::~Mp3Decoder()
{
    close();
}

bool Mp3Decoder::open(int streamType, std::string& error)
{
    close();
    if (streamType == 0) streamType = kStreamTypeAac;   // what this build asks for
    if (streamType != kStreamTypeAac && streamType != kStreamTypeMpeg1Audio &&
        streamType != kStreamTypeMpeg2Audio) {
        error = "This build decodes AAC and MP3 only";
        return false;
    }
    streamType_ = streamType;
    scratch_.clear();
    skipBytes_     = 0;
    taggedChecked_ = false;
    complained_    = false;
    error.clear();
    return true;
}

void Mp3Decoder::close()
{
    if (handle_) {
        AMediaCodec* codec = (AMediaCodec*)handle_;
        AMediaCodec_stop(codec);
        AMediaCodec_delete(codec);
        handle_ = nullptr;
    }
    scratch_.clear();
    scratch_.shrink_to_fit();
    sampleRate_ = 0;
    channels_   = 0;
}

bool Mp3Decoder::decode(const uint8_t* data, size_t length, const PcmFn& onPcm)
{
    const bool aac = streamType_ == kStreamTypeAac;
    if (data && length) scratch_.insert(scratch_.end(), data, data + length);

    // The tag arrives before anything else and may be longer than one read,
    // so this counts down across calls.
    if (skipBytes_ > 0) {
        const size_t drop = std::min(skipBytes_, scratch_.size());
        scratch_.erase(scratch_.begin(), scratch_.begin() + (long)drop);
        skipBytes_ -= drop;
        if (skipBytes_ > 0) return true;
    }
    if (!taggedChecked_ && scratch_.size() >= 10) {
        taggedChecked_ = true;
        const size_t tag = Id3Length(scratch_.data(), scratch_.size());
        if (tag > 0) {
            LOGF("[audio] skipping a %lu byte ID3 tag", (unsigned long)tag);
            const size_t drop = std::min(tag, scratch_.size());
            scratch_.erase(scratch_.begin(), scratch_.begin() + (long)drop);
            skipBytes_ = tag - drop;
            if (skipBytes_ > 0) return true;
        }
    }

    size_t at = 0;
    for (;;) {
        Frame frame;
        const uint8_t* from = scratch_.data() + at;
        const size_t available = scratch_.size() - at;
        const bool found = aac ? NextAdts(from, available, &frame)
                               : NextMpeg(from, available, &frame);
        if (!found) break;

        if (!handle_ && !start(frame.rate, frame.channels, frame.objectType,
                               frame.rateIndex)) {
            return false;
        }

        AMediaCodec* codec = (AMediaCodec*)handle_;
        const ssize_t index =
            AMediaCodec_dequeueInputBuffer(codec, kDequeueTimeoutUs);
        if (index < 0) break;   // no room; the rest stays in the scratch

        size_t capacity = 0;
        uint8_t* input = AMediaCodec_getInputBuffer(codec, (size_t)index,
                                                    &capacity);
        if (!input || capacity < frame.length) {
            AMediaCodec_queueInputBuffer(codec, (size_t)index, 0, 0, 0, 0);
            return false;
        }
        // The header is described once through the codec config, so what
        // goes in is the payload behind it.
        const size_t payload = frame.length - frame.header;
        std::memcpy(input, from + frame.offset + frame.header, payload);
        AMediaCodec_queueInputBuffer(codec, (size_t)index, 0, payload, 0, 0);

        at += frame.offset + frame.length;
        drain(onPcm);
    }

    if (at > 0) scratch_.erase(scratch_.begin(), scratch_.begin() + (long)at);
    if (handle_) drain(onPcm);

    if (scratch_.size() > kScratchLimit) {
        // Said once: at a few thousand a second it buries the log.
        if (!complained_) {
            complained_ = true;
            LOGF("[audio] no frame in %lu bytes of %s; dropping",
                 (unsigned long)scratch_.size(), aac ? "aac" : "mpeg");
        }
        scratch_.clear();
        return false;
    }
    return true;
}

bool Mp3Decoder::start(int rate, int channels, int objectType, int rateIndex)
{
    const bool aac = streamType_ == kStreamTypeAac;
    const char* mime = aac ? "audio/mp4a-latm" : "audio/mpeg";

    AMediaFormat* format = AMediaFormat_new();
    AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, rate);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, channels);

    // The two byte AudioSpecificConfig the ADTS header describes. Whether a
    // decoder parses ADTS itself is up to the device; every one of them takes
    // the config, so it is built here and the headers are dropped.
    uint8_t config[2];
    if (aac) {
        config[0] = (uint8_t)((objectType << 3) | (rateIndex >> 1));
        config[1] = (uint8_t)(((rateIndex & 1) << 7) | (channels << 3));
        AMediaFormat_setBuffer(format, "csd-0", config, sizeof(config));
    }

    AMediaCodec* codec = AMediaCodec_createDecoderByType(mime);
    if (!codec) {
        LOGF("[audio] no %s decoder on this device", mime);
        AMediaFormat_delete(format);
        return false;
    }

    const media_status_t status =
        AMediaCodec_configure(codec, format, nullptr, nullptr, 0);
    AMediaFormat_delete(format);
    if (status != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK) {
        LOGF("[audio] %s decoder failed to start: %d", mime, (int)status);
        AMediaCodec_delete(codec);
        return false;
    }

    handle_ = codec;
    sampleRate_ = rate;
    channels_   = channels;
    LOGF("[audio] %s, %d Hz, %d channel(s)", aac ? "aac" : "mp3", rate, channels);
    return true;
}

void Mp3Decoder::drain(const PcmFn& onPcm)
{
    AMediaCodec* codec = (AMediaCodec*)handle_;
    for (;;) {
        AMediaCodecBufferInfo info;
        const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, 0);

        if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* format = AMediaCodec_getOutputFormat(codec);
            if (format) {
                int32_t rate = 0, channels = 0;
                AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
                AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT,
                                      &channels);
                if (rate > 0)     sampleRate_ = rate;
                if (channels > 0) channels_   = channels;
                AMediaFormat_delete(format);
            }
            continue;
        }
        if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (index < 0) return;

        size_t capacity = 0;
        const uint8_t* output =
            AMediaCodec_getOutputBuffer(codec, (size_t)index, &capacity);
        if (output && info.size > 0) onPcm(output + info.offset, info.size);
        AMediaCodec_releaseOutputBuffer(codec, (size_t)index, false);
    }
}

#endif  // BJ_AUDIO_MEDIACODEC
