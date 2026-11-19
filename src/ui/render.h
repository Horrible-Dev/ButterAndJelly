// SPDX-License-Identifier: GPL-2.0-or-later

// render.h: drawing helpers over SDL_Renderer.
//
// Text is cached as a texture keyed by content, size and color; rasterizing
// otherwise happens on every call.

#pragma once

#include <map>
#include <string>
#include <tuple>
#include <vector>

#include <SDL.h>

#include "ui/palette.h"
#include "ui/text_font.h"

enum class FontSize { Small, Body, Title, Huge, Display };
enum class Align    { Left, Center, Right };


class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    bool init(SDL_Renderer* sdl, const std::string& fontDir);
    void shutdown();

    // Output pixels per layout unit. Glyphs are cut at this multiple and
    // drawn back down, or a scaled frame stretches text rasterized small.
    void setPixelScale(float scale);
    float pixelScale() const { return pixelScale_; }

    SDL_Renderer* sdl() const { return sdl_; }

    // Scales a size in layout units up to the pixels it will cover, for
    // asking the server or the decoder for an image at its real size.
    int toPixels(int units) const { return (int)(units * pixelScale_ + 0.5f); }

    // ---- clipping ----
    // Layout units. Nested pushes intersect, so a row inside a panel cannot
    // draw outside it.
    void pushClip(const SDL_Rect& r);
    void popClip();

    // ---- primitives ----
    void clear(Color c);
    void fillRect(const SDL_Rect& r, Color c);
    // A stretched one-dimensional texture, so the hardware interpolates it.
    // A run of flat rectangles bands instead.
    void fillGradient(const SDL_Rect& r, Color c, bool horizontal,
                      int fromAlpha, int toAlpha);
    void strokeRect(const SDL_Rect& r, Color c, int thickness = 1);
    // Rounded corners are drawn as a cross plus four quarter-circles. Cheap
    // enough for a handful of panels; not meant for hundreds.
    void fillRoundedRect(const SDL_Rect& r, int radius, Color c);
    // Drawn rather than taken from the text face, which is not guaranteed to
    // carry one. `count` puts several behind each other.
    void drawChevron(const SDL_Rect& box, int thickness, Color c,
                     bool pointRight = false, int count = 1);

    // Draws `tex` inside `dst`, preserving aspect and cropping the overflow.
    void drawTextureCover(SDL_Texture* tex, const SDL_Rect& dst);

    // ---- text ----
    void drawText(const std::string& text, int x, int y,
                  FontSize size, Color c, Align align = Align::Left);
    // Wraps to `maxWidth`, stops after `maxLines`, ellipsising the last line.
    // Returns the height actually used.
    int  drawTextWrapped(const std::string& text, int x, int y, int maxWidth,
                         FontSize size, Color c, int maxLines = 3);
    // What drawTextWrapped would return, without drawing. For laying out
    // around a block whose height depends on how the words fall.
    int  wrappedHeight(const std::string& text, int maxWidth, FontSize size,
                       int maxLines = 3);
    // Single line, ellipsised to fit. Returns the width drawn.
    int  drawTextClipped(const std::string& text, int x, int y, int maxWidth,
                         FontSize size, Color c, Align align = Align::Left);

    // ---- input glyphs ----
    // A second face holding controller and key symbols, swapped when the
    // viewer picks up a different device. Hint bar sizes only.
    bool setIconFont(const std::string& path);
    bool hasIconFont() const;
    void drawIcon(const std::string& utf8, int x, int y, Color c);
    int  iconWidth(const std::string& utf8);
    int  iconHeight() const;

    // ---- interface icons ----
    // Material's face, kept apart from the prompt face above, which is
    // swapped per device. Opened once and large, then fitted down.
    bool setUiIconFont(const std::string& path);
    bool hasUiIconFont() const;
    // Centered in `box` and fitted to it, keeping the glyph square.
    void drawUiIcon(const std::string& utf8, const SDL_Rect& box, Color c);

    int  textWidth(const std::string& text, FontSize size);
    int  lineHeight(FontSize size);

    // Frees cached text textures once the cache grows past a soft limit.
    void trimTextCache(size_t maxEntries = 512);

    // Drops every cached texture. Needed after the console takes the
    // foreground away, which invalidates what the GPU was holding.
    void clearTextCache();

private:
    struct CachedText {
        SDL_Texture* texture = nullptr;
        int w = 0, h = 0;
        Uint32 lastUsedFrame = 0;
    };

    const TextFont* fontFor(FontSize size) const;
    CachedText* acquire(const std::string& text, FontSize size, Color c);
    // Icons share the cache; the size slot is offset so a glyph and a string
    // that happen to match cannot collide.
    CachedText* acquireIcon(const std::string& utf8, Color c);
    CachedText* acquireUiIcon(const std::string& utf8, Color c);
    // One per (direction, from, to). There are only a handful in the app,
    // and each is 256 texels.
    SDL_Texture* rampFor(bool horizontal, int fromAlpha, int toAlpha);
    std::map<Uint32, SDL_Texture*> ramps_;

    bool openFonts();

    // Deepest last. Kept so a pop restores what the level above wanted
    // rather than simply turning clipping off.
    std::vector<SDL_Rect> clips_;

    SDL_Renderer* sdl_ = nullptr;
    std::string fontDir_;
    float    pixelScale_ = 1.0f;
    TextFont fonts_[5];
    TextFont iconFont_;
    TextFont uiIconFont_;
    std::string iconFontPath_;
    std::string uiIconFontPath_;

    using CacheKey = std::tuple<std::string, int, Uint32>;
    std::map<CacheKey, CachedText> textCache_;
    Uint32 frame_ = 0;

public:
    // Bumped once per frame so the cache can evict what nobody drew.
    void beginFrame() { ++frame_; }
};
