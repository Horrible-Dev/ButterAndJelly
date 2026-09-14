// SPDX-License-Identifier: GPL-2.0-or-later

// H.264 and HEVC through MediaCodec, which is the only decoder on a phone
// worth using: software decode of 1080p there burns the battery.
//
// Output goes to byte buffers rather than a Surface, because the renderer
// wants the planes itself. That costs the ability to let the compositor
// handle scaling, and buys a pipeline identical to every other platform.

#include "core/video_decoder.h"

#include "core/log.h"
#include "core/ts_demux.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <cstring>
#include <vector>

namespace {

// MediaCodec's own names for the two layouts this build can render.
constexpr int32_t kColorI420 = 19;   // COLOR_FormatYUV420Planar
constexpr int32_t kColorNv12 = 21;   // COLOR_FormatYUV420SemiPlanar

constexpr int64_t kDequeueTimeoutUs = 10000;

// Walks Annex-B start codes and returns the first NAL of the wanted type,
// start code included, which is the form csd expects. H.264 keeps the type in
// the low five bits of one byte; HEVC uses six bits of a two byte header.
bool FindNal(const uint8_t* data, size_t length, bool hevc, int wantType,
             const uint8_t** out, size_t* outLength)
{
    size_t i = 0;
    size_t start = 0;
    int    type  = -1;

    while (i + 3 <= length) {
        const bool three = data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1;
        const bool four  = i + 4 <= length && data[i] == 0 && data[i + 1] == 0 &&
                           data[i + 2] == 0 && data[i + 3] == 1;
        if (!three && !four) { ++i; continue; }

        const size_t codeLength = four ? 4 : 3;
        if (type == wantType) {
            *out = data + start;
            *outLength = i - start;
            return true;
        }
        start = i;
        i += codeLength;
        if (i >= length) break;
        type = hevc ? ((data[i] >> 1) & 0x3f) : (data[i] & 0x1f);
    }

    if (type == wantType && start < length) {
        *out = data + start;
        *outLength = length - start;
        return true;
    }
    return false;
}

class MediaCodecDecoder : public VideoDecoder {
public:
    ~MediaCodecDecoder() override { close(); }

    bool open(int streamType, int maxWidth, int maxHeight,
              std::string& error) override
    {
        hevc_ = (streamType == kStreamTypeHevc);
        mime_ = hevc_ ? "video/hevc" : "video/avc";
        name_ = hevc_ ? "MediaCodec HEVC" : "MediaCodec H.264";
        maxWidth_  = maxWidth  > 0 ? maxWidth  : 1920;
        maxHeight_ = maxHeight > 0 ? maxHeight : 1080;
        error.clear();
        return true;
    }

    void close() override
    {
        if (codec_) {
            AMediaCodec_stop(codec_);
            AMediaCodec_delete(codec_);
            codec_ = nullptr;
        }
        started_ = false;
    }

    bool decode(const uint8_t* annexB, size_t length, int64_t pts,
                const FrameFn& onFrame) override
    {
        if (!started_ && !start(annexB, length)) return false;

        ssize_t index = AMediaCodec_dequeueInputBuffer(codec_, kDequeueTimeoutUs);
        if (index >= 0) {
            size_t capacity = 0;
            uint8_t* input = AMediaCodec_getInputBuffer(codec_, (size_t)index,
                                                        &capacity);
            if (!input || capacity < length) {
                LOGF("[mediacodec] input buffer too small: %lu < %lu",
                     (unsigned long)capacity, (unsigned long)length);
                AMediaCodec_queueInputBuffer(codec_, (size_t)index, 0, 0, 0, 0);
                return false;
            }
            std::memcpy(input, annexB, length);
            // The 90kHz clock the demuxer works in, in microseconds.
            AMediaCodec_queueInputBuffer(codec_, (size_t)index, 0, length,
                                         pts * 100 / 9, 0);
        }

        drain(onFrame, false);
        return true;
    }

    void flush(const FrameFn& onFrame) override
    {
        if (!started_) return;

        ssize_t index = AMediaCodec_dequeueInputBuffer(codec_, kDequeueTimeoutUs);
        if (index >= 0) {
            AMediaCodec_queueInputBuffer(codec_, (size_t)index, 0, 0, 0,
                                         AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        }
        drain(onFrame, true);
    }

    const char* name() const override { return name_; }

private:
    bool start(const uint8_t* annexB, size_t length)
    {
        // H.264 numbers SPS 7 and PPS 8; HEVC numbers VPS 32, SPS 33, PPS 34
        // and wants all three in one csd-0 rather than a buffer each.
        const uint8_t* vps = nullptr; size_t vpsLength = 0;
        const uint8_t* sps = nullptr; size_t spsLength = 0;
        const uint8_t* pps = nullptr; size_t ppsLength = 0;

        const bool haveSets =
            hevc_ ? (FindNal(annexB, length, true, 32, &vps, &vpsLength) &&
                     FindNal(annexB, length, true, 33, &sps, &spsLength) &&
                     FindNal(annexB, length, true, 34, &pps, &ppsLength))
                  : (FindNal(annexB, length, false, 7, &sps, &spsLength) &&
                     FindNal(annexB, length, false, 8, &pps, &ppsLength));
        if (!haveSets) {
            // Playback opens on a keyframe, so this only happens if the
            // server handed over a stream that never carries parameter sets.
            LOGV("[mediacodec] waiting for parameter sets");
            return false;
        }

        AMediaFormat* format = AMediaFormat_new();
        AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime_);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, maxWidth_);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, maxHeight_);
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorNv12);
        if (hevc_) {
            std::vector<uint8_t> csd;
            csd.insert(csd.end(), vps, vps + vpsLength);
            csd.insert(csd.end(), sps, sps + spsLength);
            csd.insert(csd.end(), pps, pps + ppsLength);
            AMediaFormat_setBuffer(format, "csd-0", csd.data(), csd.size());
        } else {
            AMediaFormat_setBuffer(format, "csd-0", (void*)sps, spsLength);
            AMediaFormat_setBuffer(format, "csd-1", (void*)pps, ppsLength);
        }

        codec_ = AMediaCodec_createDecoderByType(mime_);
        if (!codec_) {
            LOGF("[mediacodec] no %s decoder on this device", mime_);
            AMediaFormat_delete(format);
            return false;
        }

        media_status_t status =
            AMediaCodec_configure(codec_, format, nullptr, nullptr, 0);
        AMediaFormat_delete(format);
        if (status != AMEDIA_OK) {
            LOGF("[mediacodec] configure failed: %d", (int)status);
            close();
            return false;
        }
        if (AMediaCodec_start(codec_) != AMEDIA_OK) {
            LOGF("[mediacodec] start failed");
            close();
            return false;
        }

        started_ = true;
        LOGF("[mediacodec] %s up to %dx%d", name_, maxWidth_, maxHeight_);
        return true;
    }

    void readOutputFormat()
    {
        AMediaFormat* format = AMediaCodec_getOutputFormat(codec_);
        if (!format) return;

        AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &width_);
        AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &height_);
        AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, &color_);
        // Spelled out rather than using the AMEDIAFORMAT_KEY constants,
        // which the NDK only declares from API 28.
        if (!AMediaFormat_getInt32(format, "stride", &stride_) || stride_ <= 0) {
            stride_ = width_;
        }
        if (!AMediaFormat_getInt32(format, "slice-height", &sliceHeight_) ||
            sliceHeight_ <= 0) {
            sliceHeight_ = height_;
        }

        // The decoder pads to macroblocks and reports the picture it actually
        // wants shown separately.
        int32_t left = 0, top = 0, right = 0, bottom = 0;
        if (AMediaFormat_getInt32(format, "crop-left", &left) &&
            AMediaFormat_getInt32(format, "crop-right", &right) &&
            AMediaFormat_getInt32(format, "crop-top", &top) &&
            AMediaFormat_getInt32(format, "crop-bottom", &bottom)) {
            if (right >= left && bottom >= top) {
                width_  = right - left + 1;
                height_ = bottom - top + 1;
            }
        }

        AMediaFormat_delete(format);
        LOGF("[mediacodec] %dx%d, color format %d, stride %d", width_, height_,
             color_, stride_);
    }

    void drain(const FrameFn& onFrame, bool untilEnd)
    {
        for (;;) {
            AMediaCodecBufferInfo info;
            const ssize_t index = AMediaCodec_dequeueOutputBuffer(
                codec_, &info, untilEnd ? kDequeueTimeoutUs : 0);

            if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                readOutputFormat();
                continue;
            }
            if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (index < 0) return;

            size_t capacity = 0;
            const uint8_t* output =
                AMediaCodec_getOutputBuffer(codec_, (size_t)index, &capacity);
            if (output && info.size > 0 && width_ > 0) {
                emit(output + info.offset, info.presentationTimeUs, onFrame);
            }
            AMediaCodec_releaseOutputBuffer(codec_, (size_t)index, false);

            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) return;
        }
    }

    void emit(const uint8_t* output, int64_t ptsUs, const FrameFn& onFrame)
    {
        if (color_ != kColorNv12 && color_ != kColorI420) {
            if (!complained_) {
                complained_ = true;
                LOGF("[mediacodec] unsupported color format %d", color_);
            }
            return;
        }

        Nv12View view;
        view.luma   = output;
        view.chroma = output + (size_t)stride_ * sliceHeight_;
        view.width  = width_;
        view.height = height_;
        view.lumaStride   = stride_;
        view.chromaStride = color_ == kColorNv12 ? stride_ : stride_ / 2;
        view.chromaLayout = color_ == kColorNv12 ? ChromaLayout::Interleaved
                                                 : ChromaLayout::Planar;
        view.pts = ptsUs * 9 / 100;
        onFrame(view);
    }

    AMediaCodec* codec_ = nullptr;
    bool hevc_       = false;
    const char* mime_ = "video/avc";
    const char* name_ = "MediaCodec H.264";
    bool started_    = false;
    bool complained_ = false;
    int  maxWidth_   = 0;
    int  maxHeight_  = 0;

    int32_t width_  = 0;
    int32_t height_ = 0;
    int32_t stride_ = 0;
    int32_t sliceHeight_ = 0;
    int32_t color_  = 0;
};

}  // namespace

std::unique_ptr<VideoDecoder> VideoDecoder::Create()
{
    return std::unique_ptr<VideoDecoder>(new MediaCodecDecoder());
}
