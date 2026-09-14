// SPDX-License-Identifier: GPL-2.0-or-later

// image_load_sdl.cpp: the SDL_image implementation.

#include "ui/image_load.h"

#include "ui/image_scale.h"

#if BJ_IMAGE_SDL

#include <SDL_image.h>

namespace Image {

bool Init()
{
    const int wanted = IMG_INIT_JPG | IMG_INIT_PNG;
    return (IMG_Init(wanted) & wanted) != 0;
}

void Quit() { IMG_Quit(); }

const char* LastError() { return IMG_GetError(); }

SDL_Texture* LoadTexture(SDL_Renderer* renderer, const std::string& path,
                         int maxW, int maxH)
{
    SDL_Surface* loaded = IMG_Load(path.c_str());
    if (!loaded) return nullptr;

    if (!WorthScaling(loaded->w, loaded->h, maxW, maxH)) {
        SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, loaded);
        SDL_FreeSurface(loaded);
        return tex;
    }

    // Through a known format, since the file could have arrived as anything
    // and the scaler reads packed 32 bit.
    SDL_Surface* src = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(loaded);
    if (!src) return nullptr;

    int dw = 0, dh = 0;
    ScaledSize(src->w, src->h, maxW, maxH, &dw, &dh);

    SDL_Surface* dst = SDL_CreateRGBSurfaceWithFormat(0, dw, dh, 32,
                                                      SDL_PIXELFORMAT_ARGB8888);
    if (!dst) {
        SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, src);
        SDL_FreeSurface(src);
        return tex;
    }

    SDL_LockSurface(src);
    SDL_LockSurface(dst);
    BoxScale((const Uint32*)src->pixels, src->w, src->h,
             (Uint32*)dst->pixels, dw, dh);
    SDL_UnlockSurface(dst);
    SDL_UnlockSurface(src);

    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, dst);
    SDL_FreeSurface(dst);
    SDL_FreeSurface(src);
    return tex;
}

bool SavePng(SDL_Surface* surface, const std::string& path)
{
    return IMG_SavePNG(surface, path.c_str()) == 0;
}

}  // namespace Image

#endif  // BJ_IMAGE_SDL
