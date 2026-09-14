// SPDX-License-Identifier: GPL-2.0-or-later

// palette.h: the colors, kept apart from render.h, which pulls in SDL_ttf.

#pragma once

#include <SDL.h>

struct Color {
    Uint8 r, g, b, a;
    constexpr Color(Uint8 red, Uint8 green, Uint8 blue, Uint8 alpha = 255)
        : r(red), g(green), b(blue), a(alpha) {}
};

// A restrained palette: on a TV, across a room, contrast beats decoration.
namespace Palette {
constexpr Color Background { 0x0E, 0x0F, 0x14 };
constexpr Color Panel      { 0x18, 0x1A, 0x22 };
constexpr Color PanelHi    { 0x22, 0x25, 0x30 };
constexpr Color Text       { 0xF2, 0xF3, 0xF7 };
constexpr Color TextDim    { 0x93, 0x98, 0xA8 };
constexpr Color Accent     { 0x8B, 0x5C, 0xF6 };   // Jellyfin's purple
constexpr Color AccentWarm { 0x00, 0xA4, 0xDC };   // and its blue

// The console's own color, used for its name in the title.
#if defined(__WIIU__)
constexpr Color Platform   { 0x00, 0xA4, 0xDC };   // Nintendo blue
#elif defined(_XENON)
constexpr Color Platform   { 0x52, 0xB0, 0x43 };   // Xbox 360 green
#elif defined(_XBOX)
constexpr Color Platform   { 0x9B, 0xC8, 0x00 };   // original Xbox green
#elif defined(__APPLE__)
constexpr Color Platform   { 0xF5, 0xA6, 0x23 };   // the rainbow's orange
#else
constexpr Color Platform   { 0x93, 0x98, 0xA8 };
#endif
constexpr Color Danger     { 0xE5, 0x5B, 0x5B };
// The star beside a community score. Warmer than the accent, so a rating
// reads as a rating rather than as something to press.
constexpr Color Rating     { 0xF5, 0xC2, 0x42 };
constexpr Color Shadow     { 0x00, 0x00, 0x00, 0x99 };
// Behind subtitle text, where a soft shadow would not separate it from a
// bright picture.
constexpr Color Outline    { 0x00, 0x00, 0x00 };
// A gradient from the first to the second; a flat one names the same color
// twice.
struct ServerTint { Color from; Color to; const char* name; };
inline constexpr ServerTint kServerTints[] = {
    { { 0x8B, 0x5C, 0xF6 }, { 0x5B, 0x2E, 0xC6 }, "violet"  },
    { { 0x00, 0xA4, 0xDC }, { 0x00, 0x5F, 0x9E }, "blue"    },
    { { 0x14, 0xB8, 0xA6 }, { 0x0B, 0x6E, 0x63 }, "teal"    },
    { { 0x4A, 0xC0, 0x5F }, { 0x24, 0x77, 0x33 }, "green"   },
    { { 0xF5, 0xC2, 0x42 }, { 0xC2, 0x8A, 0x0E }, "amber"   },
    { { 0xF5, 0xA6, 0x23 }, { 0xC4, 0x5D, 0x0C }, "orange"  },
    { { 0xE5, 0x5B, 0x5B }, { 0xA0, 0x28, 0x35 }, "red"     },
    { { 0x6B, 0x74, 0x8B }, { 0x30, 0x36, 0x45 }, "slate"   },
};
inline constexpr int kServerTintCount =
    (int)(sizeof(kServerTints) / sizeof(kServerTints[0]));

}  // namespace Palette
