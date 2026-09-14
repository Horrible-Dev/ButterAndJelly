// SPDX-License-Identifier: GPL-2.0-or-later

// Poster artwork, from server to texture. A pool thread downloads under
// DataDir()/art; the main thread decodes and uploads a few per frame.

#pragma once

#include "core/thread.h"

#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>

struct SDL_Renderer;
struct SDL_Texture;

class JellyfinClient;
class WorkerPool;

class ArtCache {
public:
    ArtCache(SDL_Renderer* renderer, JellyfinClient& client, WorkerPool& pool);
    ~ArtCache();

    // Tiles are layout units, so ask for the pixels they really cover.
    void setPixelScale(float scale) { pixelScale_ = scale < 1.0f ? 1.0f : scale; }

    // The texture if ready, otherwise null and starts fetching. Safe to call
    // every frame. `absoluteUrl` overrides the Jellyfin URL, for artwork
    // that lives elsewhere.
    SDL_Texture* get(const std::string& itemId,
                     const std::string& primaryTag,
                     int targetWidth,
                     int targetHeight,
                     const std::string& absoluteUrl = std::string());

    // Uploads at most `budget` decoded images. Called once per frame so a
    // burst of finished downloads cannot stall the UI.
    void processCompleted(int budget = 2);

    void clear();

    // Where a picture already fetched is sitting, so something outside the
    // renderer can use it. Empty when it has not been fetched yet.
    std::string cachedFile(const std::string& itemId,
                           const std::string& primaryTag,
                           int targetWidth, int targetHeight) const;

    // Diagnostics for the on-screen debug overlay.
    size_t textureCount() const { return textures_.size(); }
    size_t inFlightCount();

private:
    // Jellyfin's image tag, or the full URL. In the key so replaced artwork
    // gets a new file.
    static std::string cacheKey(const std::string& itemId,
                                const std::string& variant,
                                int targetWidth, int targetHeight);
    std::string diskPath(const std::string& key) const;

    SDL_Renderer*   renderer_;
    JellyfinClient& client_;
    float pixelScale_ = 1.0f;
    WorkerPool&     pool_;

    // Bounded, or a paged grid holds every poster it has shown. `used` is a
    // counter, so the least recently asked for goes first.
    struct Held {
        SDL_Texture* texture = nullptr;
        uint64_t     used    = 0;
    };
    void evictIfFull();

    std::map<std::string, Held> textures_;   // main thread only
    std::set<std::string>       failed_;     // main thread only
    uint64_t                    clock_ = 0;

    bj::Mutex            mutex_;
    std::set<std::string> inFlight_;                 // guarded
    std::deque<std::string> readyOnDisk_;            // guarded
};
