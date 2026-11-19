// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/settings.h"

#include "core/json.h"
#include "core/log.h"
#include "core/platform.h"

#include <cstdio>

namespace {

std::string SettingsPath()
{
    return Platform::DataDir() + "/settings.json";
}

const char* DisplayName(Settings::Display display)
{
    switch (display) {
        case Settings::Display::TvOnly:      return "tv";
        case Settings::Display::GamepadOnly: return "gamepad";
        case Settings::Display::TvAndGamepad:
        default:                             return "both";
    }
}

}  // namespace

void Settings::load()
{
    FILE* fp = std::fopen(Platform::NativePath(SettingsPath()).c_str(), "rb");
    if (!fp) return;

    std::string text;
    char buffer[1024];
    size_t read;
    while ((read = std::fread(buffer, 1, sizeof(buffer), fp)) > 0) {
        text.append(buffer, read);
    }
    std::fclose(fp);

    JsonDoc doc(text);
    if (!doc.valid()) return;

    const std::string mode = doc["display"].asString("both");
    if      (mode == "tv")      display = Display::TvOnly;
    else if (mode == "gamepad") display = Display::GamepadOnly;
    else                        display = Display::TvAndGamepad;

    // 0 is the direct option, not an out of range height.
    const int height = doc["playbackHeight"].asInt(BJ_DEFAULT_PLAYBACK_HEIGHT);
    if (height == 0 || (height >= 240 && height <= 4320)) playbackHeight = height;

    const int w = doc["windowWidth"].asInt(0);
    const int h = doc["windowHeight"].asInt(0);
    if (w >= 640 && h >= 480) { windowWidth = w; windowHeight = h; }
    windowX = doc["windowX"].asInt(0);
    windowY = doc["windowY"].asInt(0);
    fullscreen = doc["fullscreen"].asInt(0) != 0;
    {
        // "requestServerElsewhere" is what older builds wrote. A 1 there
        // meant a Seerr account of its own, which is Manual now.
        const std::string mode = doc["requestSetup"].asString();
        if      (mode == "paired") requestSetup = RequestSetup::Paired;
        else if (mode == "manual") requestSetup = RequestSetup::Manual;
        else if (mode == "auto")   requestSetup = RequestSetup::Automatic;
        else requestSetup = doc["requestServerElsewhere"].asInt(0) != 0
                          ? RequestSetup::Manual : RequestSetup::Automatic;
    }
    videoAudioWhenLocked = doc["videoAudioWhenLocked"].asInt(0) != 0;
    videoModeW = doc["videoModeW"].asInt(0);
    videoModeH = doc["videoModeH"].asInt(0);
    diagnostics = doc["diagnostics"].asInt(0) != 0;

    const int vbr = doc["videoBitrate"].asInt(0);
    if (vbr >= 0 && vbr <= 40000) videoBitrate = vbr;
    const int fps = doc["maxFramerate"].asInt(0);
    if (fps >= 0 && fps <= 120) maxFramerate = fps;
    const int abr = doc["audioBitrate"].asInt(192);
    if (abr >= 64 && abr <= 512) audioBitrate = abr;

    const std::string format = doc["audioFormat"].asString("auto");
    audioFormat = (format == "aac") ? AudioFormat::Aac
                : (format == "mp3") ? AudioFormat::Mp3
                                    : AudioFormat::Automatic;

    LOGF("[settings] display=%s, playback up to %dp",
         DisplayName(display), playbackHeight);
}

void Settings::save() const
{
    FILE* fp = std::fopen(Platform::NativePath(SettingsPath()).c_str(), "wb");
    if (!fp) return;
    // What this machine is. How the person likes things played moved to
    // core/profile.h; the reader above still takes those keys so a file
    // written before the move is carried over once.
    std::fprintf(fp,
        "{\n  \"display\": \"%s\",\n"
        "  \"windowWidth\": %d,\n  \"windowHeight\": %d,\n"
        "  \"windowX\": %d,\n  \"windowY\": %d,\n"
        "  \"fullscreen\": %d,\n  \"requestSetup\": \"%s\",\n"
        "  \"audioFormat\": \"%s\",\n"
        "  \"videoModeW\": %d,\n  \"videoModeH\": %d,\n"
        "  \"diagnostics\": %d\n}\n",
        DisplayName(display),
        windowWidth, windowHeight, windowX, windowY, fullscreen ? 1 : 0,
        requestSetup == RequestSetup::Manual ? "manual"
            : requestSetup == RequestSetup::Paired ? "paired" : "auto",
        audioFormat == AudioFormat::Aac ? "aac"
      : audioFormat == AudioFormat::Mp3 ? "mp3" : "auto",
        videoModeW, videoModeH,
        diagnostics ? 1 : 0);
    std::fclose(fp);
}
