// SPDX-License-Identifier: GPL-2.0-or-later

// image_scale.h: shrinking a decoded picture before it becomes a texture.
//
// The renderer filters bilinearly, which samples four texels whatever the
// ratio, so a 154 pixel logo drawn at 40 keeps a sixteenth of its pixels.
// Anything much larger than its box is averaged down once here instead.

#pragma once

#include <SDL.h>

namespace Image {

// True where `sw` by `sh` is worth reducing to fit `maxW` by `maxH`.
// Anything within a whisker of the target is left alone: resampling a
// picture that is already the right size only softens it.
inline bool WorthScaling(int sw, int sh, int maxW, int maxH)
{
    if (maxW <= 0 || maxH <= 0) return false;
    if (sw <= 0 || sh <= 0) return false;
    return sw > (maxW * 3) / 2 || sh > (maxH * 3) / 2;
}

// The size `sw` by `sh` becomes when fitted inside `maxW` by `maxH`, keeping
// its aspect. Never smaller than one pixel each way.
inline void ScaledSize(int sw, int sh, int maxW, int maxH, int* outW, int* outH)
{
    double scale = (double)maxW / (double)sw;
    const double byHeight = (double)maxH / (double)sh;
    if (byHeight < scale) scale = byHeight;
    if (scale > 1.0) scale = 1.0;

    int w = (int)(sw * scale + 0.5);
    int h = (int)(sh * scale + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *outW = w;
    *outH = h;
}

// Packed 32 bit in and out, each byte averaged on its own, so the channel
// order does not matter.
//
// Color is weighted by alpha: averaging a transparent pixel's color would
// drag a hard edge towards whatever it holds, which is usually black.
inline void BoxScale(const Uint32* src, int sw, int sh,
                     Uint32* dst, int dw, int dh)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;

    for (int y = 0; y < dh; ++y) {
        const int y0 = (y * sh) / dh;
        int y1 = ((y + 1) * sh) / dh;
        if (y1 <= y0) y1 = y0 + 1;

        for (int x = 0; x < dw; ++x) {
            const int x0 = (x * sw) / dw;
            int x1 = ((x + 1) * sw) / dw;
            if (x1 <= x0) x1 = x0 + 1;

            unsigned long long a = 0, c1 = 0, c2 = 0, c3 = 0;
            unsigned long long weight = 0;
            unsigned long long count = 0;
            for (int sy = y0; sy < y1 && sy < sh; ++sy) {
                const Uint32* row = src + (size_t)sy * (size_t)sw;
                for (int sx = x0; sx < x1 && sx < sw; ++sx) {
                    const Uint32 p = row[sx];
                    const unsigned alpha = (p >> 24) & 0xFF;
                    a  += alpha;
                    c1 += (unsigned long long)((p >> 16) & 0xFF) * alpha;
                    c2 += (unsigned long long)((p >> 8)  & 0xFF) * alpha;
                    c3 += (unsigned long long)(p         & 0xFF) * alpha;
                    weight += alpha;
                    ++count;
                }
            }
            if (count == 0) { dst[(size_t)y * (size_t)dw + x] = 0; continue; }

            const Uint32 outA = (Uint32)(a / count);
            Uint32 o1 = 0, o2 = 0, o3 = 0;
            if (weight > 0) {
                o1 = (Uint32)(c1 / weight);
                o2 = (Uint32)(c2 / weight);
                o3 = (Uint32)(c3 / weight);
            }
            dst[(size_t)y * (size_t)dw + x] =
                (outA << 24) | (o1 << 16) | (o2 << 8) | o3;
        }
    }
}

}  // namespace Image
