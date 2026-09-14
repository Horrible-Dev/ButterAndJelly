// SPDX-License-Identifier: GPL-2.0-or-later

// Decoded frames, and the color conversion for platforms that need one.
//
// A luma plane and two chroma planes at half resolution. The Wii U converts
// on the CPU, its SDL renderer taking RGB only; the 360 hands the planes to
// the GPU.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

// Interleaved is NV12, U and V alternating, from the Wii U's decoder. Planar
// is I420, U then V, from libavcodec and what SDL's YUV upload takes.
enum class ChromaLayout { Interleaved, Planar };

// Valid only for the callback that delivers it, so a hardware decoder can
// hand over its own buffer without a copy.
struct Nv12View {
    const uint8_t* luma   = nullptr;
    const uint8_t* chroma = nullptr;
    int width  = 0;
    int height = 0;
    int lumaStride   = 0;
    int chromaStride = 0;
    int64_t pts = -1;
    ChromaLayout chromaLayout = ChromaLayout::Interleaved;

    bool valid() const { return luma && chroma && width > 0 && height > 0; }
};

struct Nv12Frame {
    std::vector<uint8_t> luma;      // width x height, lumaStride per row
    std::vector<uint8_t> chroma;    // width x height/2, interleaved U,V
    int width  = 0;
    int height = 0;
    int lumaStride   = 0;
    int chromaStride = 0;
    int64_t pts = -1;               // 90kHz units
    ChromaLayout chromaLayout = ChromaLayout::Interleaved;

    // Where the V plane starts, for Planar frames. Meaningless otherwise.
    size_t vPlaneOffset() const
    {
        return (size_t)chromaStride * (height / 2);
    }

    bool valid() const { return width > 0 && height > 0 && !luma.empty(); }

    // Reuses the existing allocations where they are big enough, so a
    // recycled frame costs a memcpy and no allocation.
    void copyFrom(const Nv12View& view);
};

// Which matrix to use converting to RGB. Rec.601 for standard definition,
// Rec.709 for high definition; picking the wrong one shifts every color.
enum class ColorSpace { Bt601, Bt709 };

// Byte order in memory, not the SDL name: ARGB8888 is B,G,R,A on a little
// endian machine. Prefer PixelBytes; this is for callers with no renderer.
enum class PixelOrder { Rgba, Argb, Bgra };

// Where each channel's byte sits within a 32-bit pixel.
struct PixelBytes {
    int r = 0, g = 1, b = 2, a = 3;
};

// Turns a channel mask into the index of the byte it occupies: 0x00FF0000
// is byte 2 on a little endian machine and byte 1 on a big endian one.
PixelBytes PixelBytesFromMasks(uint32_t rMask, uint32_t gMask,
                               uint32_t bMask, uint32_t aMask);

// Picks the matrix the way every other player does: by frame height.
inline ColorSpace ColorSpaceForHeight(int height)
{
    return height >= 576 ? ColorSpace::Bt709 : ColorSpace::Bt601;
}

// On the calling thread. Too slow alone for live playback: a 720p frame
// measures 42ms on the console against a 41.7ms budget.
void ConvertNv12ToRgba(const Nv12Frame& frame,
                       uint8_t* destination,
                       int destinationStride,
                       ColorSpace space,
                       PixelOrder order = PixelOrder::Rgba);

// Packs a decoded frame into YUY2 for a texture unit that converts while
// sampling. `destination` needs width * 2 bytes a row.
void PackNv12ToYuy2(const Nv12Frame& frame,
                    uint8_t* destination,
                    int destinationStride);

// The same conversion spread across persistent worker threads. Splitting a
// 720p frame three ways takes it from 42ms to 14ms on the console.
class Nv12Converter {
public:
    // `threads` counts the calling thread, which takes a band itself rather
    // than idling. Three is right for the console's three cores.
    explicit Nv12Converter(int threads);
    ~Nv12Converter();

    Nv12Converter(const Nv12Converter&) = delete;
    Nv12Converter& operator=(const Nv12Converter&) = delete;

    // Explicit byte offsets, from the renderer's own masks.
    void convert(const Nv12Frame& frame, uint8_t* destination,
                 int destinationStride, ColorSpace space, PixelBytes bytes);

    void convert(const Nv12Frame& frame, uint8_t* destination,
                 int destinationStride, ColorSpace space,
                 PixelOrder order = PixelOrder::Rgba);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
