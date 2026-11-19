// SPDX-License-Identifier: GPL-2.0-or-later

// profile.h: who is using this copy of the app.
//
// A list of profiles with one entry in it. There is no who-is-watching
// screen yet, but a shared console can grow one without moving any data.

#pragma once

#include <string>
#include <vector>

#include "core/features.h"
#include "core/jellyfin.h"

// One streaming service, as the provider list gave it back.
//
// The id is the whole point: it is what a title's availability is matched
// against, and matching on it rather than on a name is what keeps "Amazon
// Prime Video" (included with a subscription) apart from "Amazon Video"
// (rent or buy) and from a channel add-on sold through either. Those are
// different ids wearing nearly the same logo.
struct WatchService {
    int         id = 0;
    std::string name;       // exactly as the provider list spelled it
    std::string logoPath;   // TMDB image path, empty until one is fetched
};

struct Profile {
    // What to call this person. Empty until there is a screen that asks,
    // which there is not yet.
    std::string name;
    int         face = 0;
    int         tint = 0;

    // ISO 3166-1, as watch provider data is per country. Empty means nobody
    // has been asked, which is not the same as the world.
    std::string region;

    // The services this person pays for. Ticked by hand; detection only
    // ever prefills it.
    std::vector<WatchService> services;

    // Their own TMDB key. Free, personal, and it spends nobody else's
    // quota. It buys three things: all five availability tiers rather than
    // the two a request server passes on, availability at all for someone
    // with no request server, and discovery for the same person. It does
    // not improve metadata on a library, because Jellyfin already has that
    // and mostly got it from TMDB anyway.
    std::string tmdbKey;

    std::vector<JfSavedServer> servers;

    // How this person likes things played. Kept here rather than beside the
    // window geometry because two people sharing a television want their own
    // answers. A machine that cannot reach the height asked for clamps it at
    // the point of use: the number is a wish, not a promise.
    int  playbackHeight = BJ_DEFAULT_PLAYBACK_HEIGHT;
    int  videoBitrate   = 0;
    int  maxFramerate   = 0;
    int  audioBitrate   = 192;
    bool videoAudioWhenLocked = false;
    // False for a profile written before these lived here, which is how the
    // values kept beside the window geometry find their way over once.
    bool playbackSet = false;

    // Exact, never by name. See the comment on WatchService.
    bool subscribesTo(int serviceId) const {
        for (size_t i = 0; i < services.size(); ++i) {
            if (services[i].id == serviceId) return true;
        }
        return false;
    }
};

namespace Profiles {

// The whole list, read from disk on the first call and held after that. A
// build that only ever knew servers.json is migrated on that first read.
const std::vector<Profile>& All();

// The one in use. There is exactly one until there is a screen to choose
// with, so this is what everything else asks for.
const Profile& Current();

// Hands back the current profile to be changed, and writes the file. The
// callback shape keeps every write going through one place, so nothing can
// change a profile and forget to save it.
void Update(void (*change)(Profile&, void*), void* context);

// Same, for a caller that would rather write the whole thing itself.
void Replace(const Profile& profile);

// For tests and for a factory reset. Drops what is held and forgets the
// file was ever read.
void Forget();

}  // namespace Profiles
