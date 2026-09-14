// SPDX-License-Identifier: GPL-2.0-or-later

// watch.h: where a title is streaming, and which services exist to pick from.
//
// Two backends behind one interface. A TMDB key answers with all five tiers;
// a request server passes on two. Neither is asked about anything the
// library already has.
//
// The data is JustWatch's by way of TMDB, and both are credited where shown.

#pragma once

#include <string>
#include <vector>

#include "core/jellyfin.h"

class SeerrClient;

// The id is what a profile's ticked services match on. Matching on the name
// confuses "Amazon Prime Video", a subscription, with "Amazon Video", a shop.
struct WatchProvider {
    int         id = 0;
    std::string name;
    std::string logoPath;
    int         priority = 999;   // TMDB's display order, lowest first
};

struct WatchRegion {
    std::string code;   // ISO 3166-1, "US"
    std::string name;
};

// What a viewer would have to do to watch it there. Ordered by how good the
// news is.
enum class WatchTier {
    Flatrate,   // included with a subscription
    Free,       // free to anyone, no advertising
    Ads,        // free with advertising
    Rent,
    Buy,
};

struct WatchOffer {
    WatchTier     tier = WatchTier::Flatrate;
    WatchProvider provider;
};

struct WatchAvailability {
    // Their terms ask that a link goes here, so it is kept.
    std::string             link;
    std::vector<WatchOffer> offers;
    bool                    asked = false;   // answered, even if empty
};

class WatchClient {
public:
    // `seerr` may be null. `tmdbKey` empty means fall back to it.
    void configure(SeerrClient* seerr, const std::string& tmdbKey,
                   const std::string& region);

    bool configured() const;
    // True where the answer will carry every tier rather than two of them.
    bool complete() const { return !tmdbKey_.empty(); }
    const std::string& region() const { return region_; }

    // 294 entries in the United States, so a caller shows the first dozen by
    // priority and offers the rest.
    bool providers(std::vector<WatchProvider>& out, std::string& error);
    bool regions(std::vector<WatchRegion>& out, std::string& error);

    // Straight from TMDB, in the same shape a request server's search hands
    // back, so everything downstream is unchanged.
    bool search(const std::string& query, int posterWidth,
                std::vector<JfItem>& out, std::string& error);

    // The full record for one title: genres, runtime, tagline and the cast,
    // for a page that would otherwise carry only what a search result said.
    bool title(const std::string& mediaType, const std::string& tmdbId,
               int posterWidth, JfItem& out, std::string& error);

    // What TMDB thinks is like it.
    bool recommendations(const std::string& mediaType,
                         const std::string& tmdbId, int posterWidth,
                         std::vector<JfItem>& out, std::string& error);

    // `mediaType` is "movie" or "tv", `tmdbId` as the library or the request
    // server gave it.
    bool availability(const std::string& mediaType, const std::string& tmdbId,
                      WatchAvailability& out, std::string& error);

private:
    std::string tmdbUrl(const std::string& path) const;

    SeerrClient* seerr_ = nullptr;
    std::string  tmdbKey_;
    std::string  region_;
};
