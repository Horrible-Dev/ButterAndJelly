// SPDX-License-Identifier: GPL-2.0-or-later

// H.264 on both Xboxes, in software, through libavcodec 54. Neither XDK has
// a decoder for it. Kept apart from the desktop decoder: this API predates
// avcodec_send_packet and shares almost nothing with it.

#include "core/video_decoder.h"

#include "core/ts_demux.h"

#include "core/log.h"

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
#include "libavutil/cpu.h"
}

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// libavcodec is built cdecl while the rest of this target defaults to stdcall,
// so the callback has to say so or the stack unwinds wrong on the first call.
#if defined(_XBOX) && !defined(_XENON)
  #define BJ_AVLOG_CALL __cdecl
#else
  #define BJ_AVLOG_CALL
#endif

int g_avLogCount = 0;

void BJ_AVLOG_CALL AvLogToConsole(void* avcl, int level, const char* fmt, va_list args)
{
    (void)avcl;
    if (level > AV_LOG_WARNING) return;

    // Corrupt video makes the decoder complain once per slice, which would
    // bury everything else. The first few hundred say what is wrong.
    if (g_avLogCount >= 300) return;
    ++g_avLogCount;

    char text[256];
    std::vsnprintf(text, sizeof(text), fmt, args);

    size_t length = std::strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[--length] = '\0';
    }
    if (length == 0) return;

    LOGF("[lavc] %s", text);
}

class Ffmpeg1Decoder final : public VideoDecoder {
public:
    ~Ffmpeg1Decoder() override { close(); }

    bool open(int streamType, int maxWidth, int maxHeight,
              std::string& error) override
    {
        // These consoles ask the server for H.264 and get it. MPEG-4 Part 2
        // is here because the demuxer accepts it and this libavcodec decodes
        // it; anything else means the server ignored the profile.
        AVCodecID wanted = AV_CODEC_ID_H264;
        if (streamType == kStreamTypeMpeg4Part2) wanted = AV_CODEC_ID_MPEG4;
        else if (streamType != kStreamTypeH264 && streamType != 0) {
            error = "The server sent a codec this console cannot decode";
            return false;
        }
        (void)maxWidth;
        (void)maxHeight;

        av_log_set_level(AV_LOG_WARNING);
        av_log_set_callback(AvLogToConsole);

        avcodec_register_all();

        // Not const in this version.
        AVCodec* codec = avcodec_find_decoder(wanted);
        if (!codec) { error = "libavcodec has no decoder for this codec"; return false; }

        context_ = avcodec_alloc_context3(codec);
        if (!context_) { error = "could not allocate a decoder context"; return false; }

#if defined(_XENON)
        // One per hardware thread of cores 1 and 2, where OXDK pins them.
        // Frame threading rather than slice: it scales, and its latency does
        // not matter behind a frame queue.
        context_->thread_count = 4;
        context_->thread_type  = FF_THREAD_FRAME;
#else
        // The original Xbox has one core, so more threads would only add
        // latency and per-thread frame buffers.
        context_->thread_count = 1;
#endif

        // Access units arrive whole from the demuxer, so no parser is needed.
        if (avcodec_open2(context_, codec, nullptr) < 0) {
            error = "could not open the H.264 decoder";
            close();
            return false;
        }

        frame_ = avcodec_alloc_frame();
        if (!frame_) { error = "out of memory"; close(); return false; }

#if defined(_XBOX) && !defined(_XENON)
        LOGF("[video] cpu flags 0x%x", av_get_cpu_flags());
#endif
        LOGF("[video] %s, software H.264", name());
        return true;
    }

    void close() override
    {
        if (frame_) { avcodec_free_frame(&frame_); frame_ = nullptr; }
        if (context_) {
            avcodec_close(context_);
            av_free(context_);
            context_ = nullptr;
        }
    }

    bool decode(const uint8_t* annexB, size_t length, int64_t pts,
                const FrameFn& onFrame) override
    {
        if (!context_ || !annexB || length == 0) return false;

        // The bitstream readers are allowed to run past the end, so the input
        // needs FF_INPUT_BUFFER_PADDING_SIZE bytes after it and they have to
        // be zero: non-zero padding lets a damaged stream overread.
        input_.resize(length + FF_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(input_.data(), annexB, length);
        std::memset(input_.data() + length, 0, FF_INPUT_BUFFER_PADDING_SIZE);

        AVPacket packet;
        av_init_packet(&packet);
        packet.data = input_.data();
        packet.size = (int)length;
        packet.pts  = pts;

        int got = 0;
        const int used = avcodec_decode_video2(context_, frame_, &got, &packet);
        if (used < 0) return false;
        if (got) emit(onFrame);
        return true;
    }

    void flush(const FrameFn& onFrame) override
    {
        if (!context_) return;

        // An empty packet asks for whatever is still held for reordering, and
        // keeps asking until nothing comes back.
        for (;;) {
            AVPacket packet;
            av_init_packet(&packet);
            packet.data = nullptr;
            packet.size = 0;

            int got = 0;
            if (avcodec_decode_video2(context_, frame_, &got, &packet) < 0) break;
            if (!got) break;
            emit(onFrame);
        }
    }

    const char* name() const override { return "libavcodec 54"; }

private:
    void emit(const FrameFn& onFrame)
    {
        if (!toNv12(*frame_, scratch_)) return;

        // Same contract as the console decoders: a borrowed view over a buffer
        // this decoder owns and will overwrite next time.
        Nv12View view;
        view.luma         = scratch_.luma.data();
        view.chroma       = scratch_.chroma.data();
        view.width        = scratch_.width;
        view.height       = scratch_.height;
        view.lumaStride   = scratch_.lumaStride;
        view.chromaStride = scratch_.chromaStride;
        view.pts          = scratch_.pts;
        view.chromaLayout = scratch_.chromaLayout;
        onFrame(view);
    }

    // Planar YUV420 goes downstream untouched: SDL uploads three planes and
    // the GPU converts. The Wii U interleaves to NV12 because its hardware
    // decoder produces that natively.
    static bool toNv12(const AVFrame& src, Nv12Frame& out)
    {
        if (src.width <= 0 || src.height <= 0) return false;
        if (src.format != AV_PIX_FMT_YUV420P && src.format != AV_PIX_FMT_YUVJ420P) {
            return false;
        }

        out.width  = src.width;
        out.height = src.height;
        out.lumaStride   = src.width;
        out.chromaStride = src.width / 2;
        out.chromaLayout = ChromaLayout::Planar;
        // pkt_pts, not pts: this version puts the packet's timestamp there.
        out.pts = src.pkt_pts;

        out.luma.resize((size_t)src.width * src.height);
        for (int y = 0; y < src.height; ++y) {
            std::memcpy(out.luma.data() + (size_t)y * out.lumaStride,
                        src.data[0] + (size_t)y * src.linesize[0],
                        (size_t)src.width);
        }

        // U then V, one after the other, each row tightly packed. Two runs of
        // memcpy rather than a per-sample interleave.
        const int chromaWidth  = src.width / 2;
        const int chromaHeight = src.height / 2;
        out.chroma.resize((size_t)out.chromaStride * chromaHeight * 2);
        uint8_t* uPlane = out.chroma.data();
        uint8_t* vPlane = uPlane + out.vPlaneOffset();
        for (int y = 0; y < chromaHeight; ++y) {
            std::memcpy(uPlane + (size_t)y * out.chromaStride,
                        src.data[1] + (size_t)y * src.linesize[1],
                        (size_t)chromaWidth);
            std::memcpy(vPlane + (size_t)y * out.chromaStride,
                        src.data[2] + (size_t)y * src.linesize[2],
                        (size_t)chromaWidth);
        }
        return true;
    }

    Nv12Frame       scratch_;   // reused, so repacking costs no allocation
    std::vector<uint8_t> input_; // reused, padded for the bitstream reader
    AVCodecContext* context_ = nullptr;
    AVFrame*        frame_   = nullptr;
};

}  // namespace

std::unique_ptr<VideoDecoder> BJ_DECODER_CALL VideoDecoder::Create()
{
    return std::unique_ptr<VideoDecoder>(new Ffmpeg1Decoder());
}
