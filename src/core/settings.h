// SPDX-License-Identifier: GPL-2.0-or-later

// settings.h: choices that outlive a session.
//
// Separate from the Jellyfin session, which holds credentials and is dropped
// on sign out.

#pragma once

#include <string>

#include "core/features.h"

struct Settings {
    // Which screens the app draws to. Only the Wii U has more than one.
    enum class Display { TvAndGamepad, TvOnly, GamepadOnly };

    Display display = Display::TvAndGamepad;

    // 0 is direct: nothing is re-encoded. Anything else is a height to
    // transcode down to, clamped per console to what it can decode.
    // Read for as long as a profile written before the move might still be
    // on disk, and never written back: these belong to the person now, in
    // core/profile.h.
    int playbackHeight = BJ_DEFAULT_PLAYBACK_HEIGHT;

    // kbit/s, or 0 to let the height decide.
    int videoBitrate = 0;

    // Frames per second ceiling, or 0 for whatever the source runs at.
    int maxFramerate = 0;

    // Automatic is whatever this build decodes best.
    enum class AudioFormat { Automatic, Aac, Mp3 };
    AudioFormat audioFormat = AudioFormat::Automatic;

    // Audio bitrate in kbit/s, for the transcoded case.
    int audioBitrate = 192;

    // A film carries on with the screen off, sound only.
    bool videoAudioWhenLocked = false;

    // Keeps the per frame timing out of the log unless it is wanted.
    bool diagnostics = false;

    // Automatic finds Seerr beside Jellyfin. Paired is the same account at
    // an address given by hand, for a reverse proxy. Manual is a separate
    // Seerr account.
    enum class RequestSetup { Automatic, Paired, Manual };
    RequestSetup requestSetup = RequestSetup::Automatic;

    // Whether anything but Automatic is in force, which is the question most
    // of the client actually asks.
    bool requestServerByHand() const {
        return requestSetup != RequestSetup::Automatic;
    }

    // Where the window was last left, size and corner. Zero until stored.
    // The video mode to ask for, or zero to take whatever the dashboard is
    // set to. Only the original Xbox offers a choice; everything else has
    // one screen and no say in it.
    int videoModeW = 0;
    int videoModeH = 0;

    int windowWidth  = 0;
    int windowHeight = 0;
    int windowX      = 0;
    int windowY      = 0;
    bool fullscreen  = false;


    void load();
    void save() const;
};
