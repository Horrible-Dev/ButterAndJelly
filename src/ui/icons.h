// SPDX-License-Identifier: GPL-2.0-or-later

// The glyphs the UI draws, by codepoint in Material Icons.
//
// Written as the UTF-8 bytes rather than as \u escapes: how a compiler
// encodes a universal character name in a narrow literal is not something
// five toolchains agree on, and one of ours is a decade old.

#pragma once

namespace Icon {

inline constexpr const char* Play      = "\xee\x80\xb7";  // play_arrow U+E037
inline constexpr const char* Pause     = "\xee\x80\xb4";  // pause U+E034
inline constexpr const char* Previous  = "\xee\x81\x85";  // skip_previous U+E045
inline constexpr const char* Next      = "\xee\x81\x84";  // skip_next U+E044
inline constexpr const char* Shuffle   = "\xee\x81\x83";  // shuffle U+E043
inline constexpr const char* Stop      = "\xee\x81\x87";  // stop U+E047
inline constexpr const char* Repeat    = "\xee\x81\x80";  // repeat U+E040
inline constexpr const char* Star      = "\xee\xa0\xb8";  // star U+E838
inline constexpr const char* Check     = "\xee\xa1\xb6";  // done U+E876
inline constexpr const char* Heart     = "\xee\xa1\xbd";  // favorite U+E87D
inline constexpr const char* More      = "\xee\x97\x94";  // more_vert U+E5D4
inline constexpr const char* Trailer   = "\xee\x80\xac";  // movie U+E02C
inline constexpr const char* Versions  = "\xee\x81\x8a";  // video_library U+E04A
inline constexpr const char* Gear      = "\xee\xa2\xb8";  // settings U+E8B8
// The badges a search result wears when it is not in the library.
inline constexpr const char* OpenIn    = "\xee\xa2\x9e";  // open_in_new U+E89E
inline constexpr const char* Add       = "\xee\x85\x85";  // add U+E145
inline constexpr const char* Waiting   = "\xee\xa2\x8b";  // hourglass_empty U+E88B
inline constexpr const char* Search    = "\xee\xa2\xb6";  // search U+E8B6
inline constexpr const char* Close     = "\xee\x97\x8d";  // close U+E5CD

// The glyphs a server profile can wear. Twelve is enough to tell a handful
// of servers apart at a glance and few enough to show without a scroll.
struct ServerFace { const char* glyph; const char* name; };
inline constexpr ServerFace kServerFaces[] = {
    { "\xee\x80\xac", "movie" },
    { "\xee\x98\xb9", "live tv" },
    { "\xee\x8c\xb3", "tv" },
    { "\xee\xa3\x9a", "theaters" },
    { "\xee\x90\x85", "music note" },
    { "\xee\x80\x99", "album" },
    { "\xef\x80\x9f", "headphones" },
    { "\xee\x80\xbe", "radio" },
    { "\xee\x80\xb0", "library music" },
    { "\xee\x95\x8d", "local movies" },
    { "\xee\xa2\x8a", "home" },
    { "\xee\x8a\xbd", "cloud" },
};
inline constexpr int kServerFaceCount =
    (int)(sizeof(kServerFaces) / sizeof(kServerFaces[0]));

}  // namespace Icon
