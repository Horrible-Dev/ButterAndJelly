// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/render.h"

#include "core/log.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

int PixelSizeFor(FontSize size)
{
    // Sized for a 1280x720 TV signal viewed from a couch, not a monitor.
    switch (size) {
        case FontSize::Small:   return 18;
        case FontSize::Body:    return 22;
        case FontSize::Title:   return 30;
        case FontSize::Huge:    return 44;
        case FontSize::Display: return 96;
    }
    return 22;
}

Uint32 PackColor(Color c)
{
    return ((Uint32)c.r << 24) | ((Uint32)c.g << 16) |
           ((Uint32)c.b << 8)  | (Uint32)c.a;
}

int NextPowerOfTwo(int value)
{
    int result = 1;
    while (result < value) result <<= 1;
    return result;
}

// SDL_CreateTextureFromSurface everywhere but the Xbox 360, where static
// textures all sample one texture's pixels and streaming ones do not.
SDL_Texture* TextureFromSurface(SDL_Renderer* renderer, SDL_Surface* surface)
{
#if !defined(_XENON)
    return SDL_CreateTextureFromSurface(renderer, surface);
#else
    // Both text backends already produce ARGB8888, which is also the only
    // format this renderer advertises; convert anyway rather than assume.
    SDL_Surface* source = surface;
    SDL_Surface* converted = nullptr;
    if (surface->format->format != SDL_PIXELFORMAT_ARGB8888) {
        converted = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ARGB8888, 0);
        if (!converted) return nullptr;
        source = converted;
    }

    // Power of two in both directions, or the texture samples another one's
    // pixels. Drawn from the top left with a source rect, so the padding
    // costs only memory.
    const int texW = NextPowerOfTwo(source->w);
    const int texH = NextPowerOfTwo(source->h);

    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             texW, texH);
    if (texture) {
        void* pixels = nullptr;
        int   pitch  = 0;
        if (SDL_LockTexture(texture, nullptr, &pixels, &pitch) == 0) {
            // Cleared first: the padding is sampled at the edges by a linear
            // filter, and whatever the allocator left there is not black.
            SDL_memset(pixels, 0, (size_t)pitch * texH);
            const int rowBytes = source->w * 4;
            for (int y = 0; y < source->h; ++y) {
                SDL_memcpy((Uint8*)pixels + (size_t)y * pitch,
                           (const Uint8*)source->pixels + (size_t)y * source->pitch,
                           (size_t)rowBytes);
            }
            SDL_UnlockTexture(texture);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        } else {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }
    }

    if (converted) SDL_FreeSurface(converted);
    return texture;
#endif
}

}  // namespace

Renderer::~Renderer()
{
    shutdown();
}

bool Renderer::openFonts()
{
    const std::string regular = fontDir_ + "/NotoSans-Regular.ttf";
    const std::string bold    = fontDir_ + "/NotoSans-Bold.ttf";

    const FontSize sizes[] = { FontSize::Small, FontSize::Body, FontSize::Title,
                               FontSize::Huge,  FontSize::Display };
    for (FontSize s : sizes) {
        // Headings carry more weight; body text stays regular.
        const bool heavy = (s == FontSize::Title || s == FontSize::Huge ||
                            s == FontSize::Display);
        const std::string& path = heavy ? bold : regular;
        fonts_[(int)s].close();
        if (!fonts_[(int)s].open(path, toPixels(PixelSizeFor(s)))) {
            LOGF("[ui] could not open %s: %s", path.c_str(), TextFont::lastError());
            return false;
        }
    }
    return true;
}

bool Renderer::init(SDL_Renderer* sdl, const std::string& fontDir)
{
    sdl_ = sdl;
    fontDir_ = fontDir;

    if (!TextFont::initLibrary()) {
        LOGF("[ui] the text backend would not start: %s", TextFont::lastError());
        return false;
    }
    return openFonts();
}

void Renderer::setPixelScale(float scale)
{
    if (scale < 1.0f) scale = 1.0f;
    // Rasterizing is not free, so ignore the rounding noise a window resize
    // produces and only recut the glyphs on a real change.
    if (scale > pixelScale_ - 0.01f && scale < pixelScale_ + 0.01f) return;

    pixelScale_ = scale;
    clearTextCache();
    openFonts();

    // The icon font is opened by path, so force the next set to take.
    const std::string icons = iconFontPath_;
    iconFontPath_.clear();
    if (!icons.empty()) setIconFont(icons);
}

void Renderer::shutdown()
{
    for (auto& entry : textCache_) {
        if (entry.second.texture) SDL_DestroyTexture(entry.second.texture);
    }
    textCache_.clear();

    for (auto& ramp : ramps_) {
        if (ramp.second) SDL_DestroyTexture(ramp.second);
    }
    ramps_.clear();

    // Every face has to go before the library does, or closing one afterwards
    // walks into a freed FreeType.
    for (TextFont& f : fonts_) f.close();
    iconFont_.close();
    iconFontPath_.clear();
    uiIconFont_.close();
    uiIconFontPath_.clear();
    TextFont::shutdownLibrary();
    sdl_ = nullptr;
}

const TextFont* Renderer::fontFor(FontSize size) const
{
    return &fonts_[(int)size];
}

namespace {
// Icons share the text cache. The slot sits past every FontSize so a glyph
// and a string cannot key to the same entry.
constexpr int kIconCacheSlot = 100;
// A slot of its own, so a controller prompt and an interface icon sharing a
// codepoint cannot collide in the cache.
constexpr int kUiIconCacheSlot = 101;
// Opened once at this height and fitted down. Generous, because scaling a
// glyph up is what makes an icon look soft and scaling one down does not.
constexpr int kUiIconPixels = 96;
}  // namespace

// ------------------------------------------------------------- primitives

void Renderer::clear(Color c)
{
    SDL_SetRenderDrawColor(sdl_, c.r, c.g, c.b, c.a);
    SDL_RenderClear(sdl_);
}

// libSDL2x's Xbox backend only reprograms the scissor when the rectangle
// changes: the enabled flag's dirty bit clears without acting, so passing
// null leaves the old scissor in force. Every path here sets a rectangle,
// and popping the last sets the whole screen.
void Renderer::pushClip(const SDL_Rect& r)
{
    SDL_Rect want = r;
    if (!clips_.empty()) {
        SDL_Rect outer = clips_.back();
        if (!SDL_IntersectRect(&outer, &r, &want)) {
            // No overlap at all. An empty rectangle rather than none, so
            // nothing draws instead of everything.
            want = { outer.x, outer.y, 0, 0 };
        }
    }
    clips_.push_back(want);
    SDL_RenderSetClipRect(sdl_, &want);
}

void Renderer::popClip()
{
    if (clips_.empty()) return;
    clips_.pop_back();
    if (!clips_.empty()) {
        SDL_Rect back = clips_.back();
        SDL_RenderSetClipRect(sdl_, &back);
        return;
    }
    int w = 0, h = 0;
    SDL_RenderGetLogicalSize(sdl_, &w, &h);
    if (w <= 0 || h <= 0) SDL_GetRendererOutputSize(sdl_, &w, &h);
    const SDL_Rect all = { 0, 0, w, h };
    SDL_RenderSetClipRect(sdl_, &all);
}

SDL_Texture* Renderer::rampFor(bool horizontal, int fromAlpha, int toAlpha)
{
    const Uint32 key = ((Uint32)(horizontal ? 1 : 0) << 16) |
                       ((Uint32)(fromAlpha & 0xFF) << 8) |
                       (Uint32)(toAlpha & 0xFF);
    auto it = ramps_.find(key);
    if (it != ramps_.end()) return it->second;

    constexpr int kSteps = 256;
    const int w = horizontal ? kSteps : 1;
    const int h = horizontal ? 1 : kSteps;

    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return nullptr;
    Uint32* pixels = (Uint32*)surf->pixels;
    for (int i = 0; i < kSteps; ++i) {
        const int a = fromAlpha + ((toAlpha - fromAlpha) * i) / (kSteps - 1);
        // White, so a color modulation at draw time decides the hue and
        // only the alpha ramp lives in the texture.
        pixels[i] = ((Uint32)(a & 0xFF) << 24) | 0x00FFFFFFu;
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(sdl_, surf);
    SDL_FreeSurface(surf);
    if (!tex) return nullptr;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    // Without this the ramp is resampled with nearest and bands exactly the
    // way the rectangles it replaced did.
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    ramps_[key] = tex;
    return tex;
}

void Renderer::fillGradient(const SDL_Rect& r, Color c, bool horizontal,
                            int fromAlpha, int toAlpha)
{
    if (r.w <= 0 || r.h <= 0) return;
    SDL_Texture* ramp = rampFor(horizontal, fromAlpha, toAlpha);
    if (!ramp) {
        // No texture to stretch, so a flat fill at the average rather than
        // nothing at all.
        Color flat = c;
        flat.a = (Uint8)((fromAlpha + toAlpha) / 2);
        fillRect(r, flat);
        return;
    }
    SDL_SetTextureColorMod(ramp, c.r, c.g, c.b);
    SDL_RenderCopy(sdl_, ramp, nullptr, &r);
    SDL_SetTextureColorMod(ramp, 255, 255, 255);
}

void Renderer::fillRect(const SDL_Rect& r, Color c)
{
    SDL_SetRenderDrawBlendMode(sdl_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(sdl_, &r);
}

void Renderer::strokeRect(const SDL_Rect& r, Color c, int thickness)
{
    SDL_SetRenderDrawBlendMode(sdl_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_, c.r, c.g, c.b, c.a);
    for (int i = 0; i < thickness; ++i) {
        SDL_Rect ring = { r.x - i, r.y - i, r.w + 2 * i, r.h + 2 * i };
        SDL_RenderDrawRect(sdl_, &ring);
    }
}

void Renderer::fillRoundedRect(const SDL_Rect& r, int radius, Color c)
{
    if (radius <= 0) { fillRect(r, c); return; }
    radius = std::min(radius, std::min(r.w, r.h) / 2);

    SDL_SetRenderDrawBlendMode(sdl_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_, c.r, c.g, c.b, c.a);

    // Middle band plus the two side bands, then the corners as scanlines.
    SDL_Rect middle = { r.x, r.y + radius, r.w, r.h - 2 * radius };
    SDL_RenderFillRect(sdl_, &middle);

    for (int dy = 0; dy < radius; ++dy) {
        const int y  = radius - dy;
        const int dx = (int)(SDL_sqrt((double)(radius * radius - y * y)) + 0.5);
        const int inset = radius - dx;

        SDL_Rect top = { r.x + inset, r.y + dy, r.w - 2 * inset, 1 };
        SDL_RenderFillRect(sdl_, &top);

        SDL_Rect bottom = { r.x + inset, r.y + r.h - dy - 1, r.w - 2 * inset, 1 };
        SDL_RenderFillRect(sdl_, &bottom);
    }
}

void Renderer::drawTextureCover(SDL_Texture* tex, const SDL_Rect& dst)
{
    if (!tex) return;

    // A texture can be larger than the image in it, since the Xbox 360 build
    // pads to a power of two, and the real size is left in the user data by
    // whoever loaded it. Falling back to the texture's own size is right
    // everywhere else.
    int tw = 0, th = 0;
    if (const void* packed = SDL_GetTextureUserData(tex)) {
        const uintptr_t bits = (uintptr_t)packed;
        tw = (int)(bits >> 16) & 0xFFFF;
        th = (int)(bits & 0xFFFF);
    }
    if (tw <= 0 || th <= 0) {
        SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th);
    }
    if (tw <= 0 || th <= 0) return;

    // Pick the source rect that fills dst without distorting the poster.
    const double dstAspect = (double)dst.w / (double)dst.h;
    const double srcAspect = (double)tw / (double)th;

    SDL_Rect src = { 0, 0, tw, th };
    if (srcAspect > dstAspect) {
        src.w = (int)(th * dstAspect + 0.5);
        src.x = (tw - src.w) / 2;
    } else {
        src.h = (int)(tw / dstAspect + 0.5);
        src.y = (th - src.h) / 2;
    }
    SDL_RenderCopy(sdl_, tex, &src, &dst);
}

// -------------------------------------------------------------------- text

Renderer::CachedText* Renderer::acquire(const std::string& text,
                                        FontSize size, Color c)
{
    if (text.empty()) return nullptr;

    const CacheKey key{ text, (int)size, PackColor(c) };
    auto it = textCache_.find(key);
    if (it != textCache_.end()) {
        it->second.lastUsedFrame = frame_;
        return &it->second;
    }

    const TextFont* font = fontFor(size);
    if (!font || !font->valid()) return nullptr;

    SDL_Surface* surf = font->render(text, c);
    if (!surf) return nullptr;

    CachedText entry;
    entry.w = surf->w;
    entry.h = surf->h;
    entry.lastUsedFrame = frame_;
    entry.texture = TextureFromSurface(sdl_, surf);
    SDL_FreeSurface(surf);

    if (!entry.texture) return nullptr;

    auto inserted = textCache_.emplace(key, entry);
    return &inserted.first->second;
}

void Renderer::drawText(const std::string& text, int x, int y,
                        FontSize size, Color c, Align align)
{
    CachedText* entry = acquire(text, size, c);
    if (!entry) return;

    // The texture is cut at the pixel scale; the rect it lands in is not.
    const int w = (int)(entry->w / pixelScale_ + 0.5f);
    const int h = (int)(entry->h / pixelScale_ + 0.5f);

    int drawX = x;
    if      (align == Align::Center) drawX = x - w / 2;
    else if (align == Align::Right)  drawX = x - w;

    SDL_Rect dst = { drawX, y, w, h };
    // The texture may be larger than the text: see TextureFromSurface.
    const SDL_Rect src = { 0, 0, entry->w, entry->h };
    SDL_RenderCopy(sdl_, entry->texture, &src, &dst);
}

// Two strokes meeting at a point, as four triangles, with a disc at each end
// and at the vertex so the corners are round like everything else here.
// Geometry rather than a glyph: the same shape at any scale, and nothing the
// font has to carry.
void Renderer::drawChevron(const SDL_Rect& box, int thickness, Color c,
                           bool pointRight, int count)
{
    if (count < 1) return;

    const SDL_Color color{ c.r, c.g, c.b, c.a };
    const float half = (float)thickness * 0.5f;
    // Two of them overlap by a third, which is how a double arrow is drawn.
    const float step  = (float)box.w * 0.34f;
    const float width = (float)box.w - step * (float)(count - 1);

    SDL_SetRenderDrawBlendMode(sdl_, SDL_BLENDMODE_BLEND);

    for (int i = 0; i < count; ++i) {
        const float left  = (float)box.x + step * (float)i;
        const float open  = pointRight ? left + width * 0.18f
                                       : left + width * 0.66f;
        const float point = pointRight ? left + width * 0.66f
                                       : left + width * 0.18f;
        const float top    = (float)box.y + (float)box.h * 0.22f;
        const float middle = (float)box.y + (float)box.h * 0.5f;
        const float bottom = (float)box.y + (float)box.h * 0.78f;

        const SDL_Vertex quads[8] = {
            { { open,  top - half },    color, { 0, 0 } },
            { { open,  top + half },    color, { 0, 0 } },
            { { point, middle + half }, color, { 0, 0 } },
            { { point, middle - half }, color, { 0, 0 } },

            { { open,  bottom - half }, color, { 0, 0 } },
            { { open,  bottom + half }, color, { 0, 0 } },
            { { point, middle + half }, color, { 0, 0 } },
            { { point, middle - half }, color, { 0, 0 } },
        };
        const int order[12] = { 0, 1, 2,  0, 2, 3,  4, 5, 6,  4, 6, 7 };
        SDL_RenderGeometry(sdl_, nullptr, quads, 8, order, 12);

        auto cap = [&](float x, float y) {
            const SDL_Rect disc = { (int)(x - half), (int)(y - half),
                                    thickness, thickness };
            fillRoundedRect(disc, thickness / 2, c);
        };
        cap(open,  top);
        cap(point, middle);
        cap(open,  bottom);
    }
}

bool Renderer::setIconFont(const std::string& path)
{
    if (path == iconFontPath_) return iconFont_.valid();

    iconFont_.close();
    iconFontPath_ = path;
    if (path.empty()) return false;

    // Kenney's glyphs sit inside a square em box, so at the text's own pixel
    // size they come out visibly smaller than the words beside them.
    if (!iconFont_.open(path, toPixels(PixelSizeFor(FontSize::Small) * 2))) {
        LOGF("[ui] no input glyphs from %s: %s", path.c_str(),
             TextFont::lastError());
        iconFontPath_.clear();
        return false;
    }
    return true;
}

bool Renderer::hasIconFont() const
{
    return iconFont_.valid();
}

bool Renderer::setUiIconFont(const std::string& path)
{
    if (path == uiIconFontPath_) return uiIconFont_.valid();

    uiIconFont_.close();
    uiIconFontPath_ = path;
    if (path.empty()) return false;

    if (!uiIconFont_.open(path, toPixels(kUiIconPixels))) {
        LOGF("[ui] no interface icons from %s: %s", path.c_str(),
             TextFont::lastError());
        uiIconFontPath_.clear();
        return false;
    }
    return true;
}

bool Renderer::hasUiIconFont() const { return uiIconFont_.valid(); }

Renderer::CachedText* Renderer::acquireUiIcon(const std::string& utf8, Color c)
{
    if (utf8.empty() || !uiIconFont_.valid()) return nullptr;

    const Uint32 packed = ((Uint32)c.r << 24) | ((Uint32)c.g << 16) |
                          ((Uint32)c.b << 8)  | (Uint32)c.a;
    const CacheKey key{ utf8, kUiIconCacheSlot, packed };

    auto it = textCache_.find(key);
    if (it != textCache_.end() && it->second.texture) {
        it->second.lastUsedFrame = frame_;
        return &it->second;
    }

    SDL_Surface* surf = uiIconFont_.render(utf8, c);
    if (!surf) return nullptr;

    CachedText entry;
    entry.w = surf->w;
    entry.h = surf->h;
    entry.lastUsedFrame = frame_;
    entry.texture = TextureFromSurface(sdl_, surf);
    SDL_FreeSurface(surf);
    if (!entry.texture) return nullptr;

    return &textCache_.emplace(key, entry).first->second;
}

void Renderer::drawUiIcon(const std::string& utf8, const SDL_Rect& box, Color c)
{
    CachedText* entry = acquireUiIcon(utf8, c);
    if (!entry || entry->w <= 0 || entry->h <= 0) return;

    // Fitted, never stretched, and centered on whatever it was given.
    const int side = (box.w < box.h ? box.w : box.h);
    int w = side, h = side;
    if (entry->w >= entry->h) {
        h = (int)((double)side * entry->h / entry->w + 0.5);
    } else {
        w = (int)((double)side * entry->w / entry->h + 0.5);
    }
    const SDL_Rect dst = { box.x + (box.w - w) / 2, box.y + (box.h - h) / 2,
                           w, h };
    const SDL_Rect src = { 0, 0, entry->w, entry->h };
    SDL_RenderCopy(sdl_, entry->texture, &src, &dst);
}

Renderer::CachedText* Renderer::acquireIcon(const std::string& utf8, Color c)
{
    if (utf8.empty() || !iconFont_.valid()) return nullptr;

    const Uint32 packed = ((Uint32)c.r << 24) | ((Uint32)c.g << 16) |
                          ((Uint32)c.b << 8)  | (Uint32)c.a;
    const CacheKey key{ utf8, kIconCacheSlot, packed };

    auto it = textCache_.find(key);
    if (it != textCache_.end() && it->second.texture) {
        it->second.lastUsedFrame = frame_;
        return &it->second;
    }

    SDL_Surface* surf = iconFont_.render(utf8, c);
    if (!surf) return nullptr;

    CachedText entry;
    entry.w = surf->w;
    entry.h = surf->h;
    entry.lastUsedFrame = frame_;
    entry.texture = TextureFromSurface(sdl_, surf);
    SDL_FreeSurface(surf);
    if (!entry.texture) return nullptr;

    return &textCache_.emplace(key, entry).first->second;
}

void Renderer::drawIcon(const std::string& utf8, int x, int y, Color c)
{
    CachedText* entry = acquireIcon(utf8, c);
    if (!entry) return;

    SDL_Rect dst = { x, y, (int)(entry->w / pixelScale_ + 0.5f),
                     (int)(entry->h / pixelScale_ + 0.5f) };
    const SDL_Rect src = { 0, 0, entry->w, entry->h };
    SDL_RenderCopy(sdl_, entry->texture, &src, &dst);
}

int Renderer::iconWidth(const std::string& utf8)
{
    if (utf8.empty() || !iconFont_.valid()) return 0;
    return (int)(iconFont_.measure(utf8) / pixelScale_ + 0.5f);
}

int Renderer::iconHeight() const
{
    if (!iconFont_.valid()) return 0;
    const int skip = iconFont_.lineSkip();
    if (skip <= 0) return PixelSizeFor(FontSize::Small) * 2;
    return (int)(skip / pixelScale_ + 0.5f);
}

int Renderer::textWidth(const std::string& text, FontSize size)
{
    if (text.empty()) return 0;
    const TextFont* font = fontFor(size);
    if (!font) return 0;
    return (int)(font->measure(text) / pixelScale_ + 0.5f);
}

int Renderer::lineHeight(FontSize size)
{
    const TextFont* font = fontFor(size);
    const int skip = font ? font->lineSkip() : 0;
    if (skip <= 0) return PixelSizeFor(size);
    return (int)(skip / pixelScale_ + 0.5f);
}

int Renderer::drawTextClipped(const std::string& text, int x, int y,
                              int maxWidth, FontSize size, Color c, Align align)
{
    if (text.empty()) return 0;

    if (textWidth(text, size) <= maxWidth) {
        drawText(text, x, y, size, c, align);
        return textWidth(text, size);
    }

    // Trim a character at a time until the ellipsised string fits. Titles are
    // short, so the linear walk is not worth optimizing.
    std::string trimmed = text;
    while (!trimmed.empty()) {
        // Do not split a UTF-8 sequence; step back over continuation bytes.
        do {
            trimmed.pop_back();
        } while (!trimmed.empty() &&
                 ((unsigned char)trimmed.back() & 0xC0) == 0x80);

        if (textWidth(trimmed + "...", size) <= maxWidth) break;
    }

    const std::string out = trimmed + "...";
    drawText(out, x, y, size, c, align);
    return textWidth(out, size);
}

int Renderer::wrappedHeight(const std::string& text, int maxWidth,
                            FontSize size, int maxLines)
{
    // The same pass with nothing drawn, so a layout measured here and drawn
    // later cannot disagree with itself.
    return drawTextWrapped(text, 0, 0, maxWidth, size, Color{0, 0, 0, 0},
                           maxLines);
}

int Renderer::drawTextWrapped(const std::string& text, int x, int y,
                              int maxWidth, FontSize size, Color c, int maxLines)
{
    if (text.empty() || maxLines <= 0) return 0;

    const int step = lineHeight(size);

    // Greedy word wrap. Good enough for overviews; no hyphenation.
    std::vector<std::string> words;
    std::string current;
    for (char ch : text) {
        if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
            if (!current.empty()) { words.push_back(current); current.clear(); }
        } else {
            current += ch;
        }
    }
    if (!current.empty()) words.push_back(current);

    int   lines = 0;
    int   drawnY = y;
    std::string line;

    for (size_t i = 0; i < words.size() && lines < maxLines; ++i) {
        const std::string candidate = line.empty() ? words[i] : line + " " + words[i];
        if (textWidth(candidate, size) <= maxWidth) {
            line = candidate;
            continue;
        }

        if (line.empty()) line = words[i];   // a single word wider than the box

        const bool lastLine = (lines + 1 == maxLines);
        if (lastLine) {
            // Everything left has to fit here or be cut off.
            std::string rest = line;
            for (size_t j = i; j < words.size(); ++j) rest += " " + words[j];
            drawTextClipped(rest, x, drawnY, maxWidth, size, c);
            return (lines + 1) * step;
        }

        drawText(line, x, drawnY, size, c);
        drawnY += step;
        ++lines;
        line = words[i];
    }

    if (!line.empty() && lines < maxLines) {
        drawTextClipped(line, x, drawnY, maxWidth, size, c);
        ++lines;
    }
    return lines * step;
}

void Renderer::clearTextCache()
{
    for (auto& entry : textCache_) {
        if (entry.second.texture) SDL_DestroyTexture(entry.second.texture);
    }
    textCache_.clear();
}

void Renderer::trimTextCache(size_t maxEntries)
{
    if (textCache_.size() <= maxEntries) return;

    // Drop anything not drawn in the last few frames.
    for (auto it = textCache_.begin(); it != textCache_.end(); ) {
        if (frame_ - it->second.lastUsedFrame > 120) {
            if (it->second.texture) SDL_DestroyTexture(it->second.texture);
            it = textCache_.erase(it);
        } else {
            ++it;
        }
    }
}
