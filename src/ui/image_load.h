// SPDX-License-Identifier: GPL-2.0-or-later

// image_load.h: decoding artwork, and writing screenshots.
//
// SDL_image where a build of it exists, stb otherwise. Only JPEG and PNG are
// ever wanted.

#pragma once

#include <string>

#include <SDL.h>

// Neither Xbox has an SDL_image build, and an APK would have to carry one.
#if defined(_XBOX) || defined(__ANDROID__)
  #define BJ_IMAGE_SDL 0
#else
  #define BJ_IMAGE_SDL 1
#endif

namespace Image {

bool Init();
void Quit();
const char* LastError();

// Decodes the file at `path` straight into a texture, or nullptr if it will
// not decode. The caller owns the texture.
//
// `maxW` and `maxH` are the size it will be drawn at. Anything much larger
// is averaged down to fit before it becomes a texture, because the renderer
// only filters bilinearly and a picture shrunk past about half comes out
// speckled. Zero means take it as it is.
SDL_Texture* LoadTexture(SDL_Renderer* renderer, const std::string& path,
                         int maxW = 0, int maxH = 0);

// Writes `surface` out as a PNG. Used for screenshots.
bool SavePng(SDL_Surface* surface, const std::string& path);

}  // namespace Image
