// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/profile.h"

#include "core/json.h"
#include "core/log.h"
#include "core/platform.h"

#include <cstdio>

namespace {

std::string ProfilePath()
{
    return Platform::DataDir() + "/profile.json";
}

// What the app wrote before it knew about people. Read once, on the way to
// writing the new file, and then left alone: an older build put back on the
// same machine should still find its servers where it left them.
std::string LegacyServersPath()
{
    return Platform::DataDir() + "/servers.json";
}

std::string ReadWholeFile(const std::string& path)
{
    FILE* fp = std::fopen(Platform::NativePath(path).c_str(), "rb");
    if (!fp) return "";

    std::string out;
    char buffer[4096];
    size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), fp)) > 0) {
        out.append(buffer, got);
    }
    std::fclose(fp);
    return out;
}

std::vector<Profile> g_profiles;
bool                 g_read = false;

JfSavedServer ServerFrom(const JsonValue& entry)
{
    JfSavedServer server;
    server.url        = entry.str("url");
    server.name       = entry.str("name");
    server.label      = entry.str("label");
    server.id         = entry.str("id");
    server.userName   = entry.str("userName");
    server.face       = entry["face"].asInt(0);
    server.tint       = entry["tint"].asInt(0);
    server.seerrSetup = entry["seerrSetup"].asInt(0);
    server.seerrUrl   = entry.str("seerrUrl");
    for (const JsonValue& way : entry["endpoints"].items()) {
        const std::string address = way.asString();
        if (!address.empty()) server.endpoints.push_back(address);
    }
    // Written by a build that knew only one address. The one it knew is the
    // list.
    if (server.endpoints.empty() && !server.url.empty()) {
        server.endpoints.push_back(server.url);
    }
    return server;
}

void WriteServer(FILE* fp, const JfSavedServer& server, const char* indent,
                 bool last)
{
    std::fprintf(fp, "%s{\n", indent);
    std::fprintf(fp, "%s  \"url\": \"%s\",\n", indent,
                 JsonEscape(server.url).c_str());
    std::fprintf(fp, "%s  \"endpoints\": [", indent);
    for (size_t e = 0; e < server.endpoints.size(); ++e) {
        std::fprintf(fp, "%s\"%s\"", e ? ", " : "",
                     JsonEscape(server.endpoints[e]).c_str());
    }
    std::fprintf(fp, "],\n");
    std::fprintf(fp, "%s  \"name\": \"%s\",\n", indent,
                 JsonEscape(server.name).c_str());
    std::fprintf(fp, "%s  \"label\": \"%s\",\n", indent,
                 JsonEscape(server.label).c_str());
    std::fprintf(fp, "%s  \"id\": \"%s\",\n", indent,
                 JsonEscape(server.id).c_str());
    std::fprintf(fp, "%s  \"userName\": \"%s\",\n", indent,
                 JsonEscape(server.userName).c_str());
    std::fprintf(fp, "%s  \"face\": %d,\n", indent, server.face);
    std::fprintf(fp, "%s  \"tint\": %d,\n", indent, server.tint);
    std::fprintf(fp, "%s  \"seerrSetup\": %d,\n", indent, server.seerrSetup);
    std::fprintf(fp, "%s  \"seerrUrl\": \"%s\"\n", indent,
                 JsonEscape(server.seerrUrl).c_str());
    std::fprintf(fp, "%s}%s\n", indent, last ? "" : ",");
}

void WriteAll(const std::vector<Profile>& profiles)
{
    FILE* fp = std::fopen(Platform::NativePath(ProfilePath()).c_str(), "wb");
    if (!fp) {
        LOGF("[profile] could not write %s", ProfilePath().c_str());
        return;
    }

    std::fprintf(fp, "{\n  \"profiles\": [\n");
    for (size_t p = 0; p < profiles.size(); ++p) {
        const Profile& profile = profiles[p];
        std::fprintf(fp, "    {\n");
        std::fprintf(fp, "      \"name\": \"%s\",\n",
                     JsonEscape(profile.name).c_str());
        std::fprintf(fp, "      \"face\": %d,\n", profile.face);
        std::fprintf(fp, "      \"tint\": %d,\n", profile.tint);
        std::fprintf(fp, "      \"region\": \"%s\",\n",
                     JsonEscape(profile.region).c_str());
        std::fprintf(fp, "      \"tmdbKey\": \"%s\",\n",
                     JsonEscape(profile.tmdbKey).c_str());
        std::fprintf(fp, "      \"playbackHeight\": %d,\n", profile.playbackHeight);
        std::fprintf(fp, "      \"videoBitrate\": %d,\n", profile.videoBitrate);
        std::fprintf(fp, "      \"maxFramerate\": %d,\n", profile.maxFramerate);
        std::fprintf(fp, "      \"audioBitrate\": %d,\n", profile.audioBitrate);
        std::fprintf(fp, "      \"videoAudioWhenLocked\": %d,\n",
                     profile.videoAudioWhenLocked ? 1 : 0);
        std::fprintf(fp, "      \"autoplayNext\": %d,\n",
                     profile.autoplayNext ? 1 : 0);

        std::fprintf(fp, "      \"seriesTracks\": [\n");
        for (size_t i = 0; i < profile.seriesTracks.size(); ++i) {
            const TrackChoice& c = profile.seriesTracks[i];
            std::fprintf(fp,
                         "        { \"series\": \"%s\", \"audio\": \"%s\", "
                         "\"subtitle\": \"%s\", \"forced\": %d, \"off\": %d }%s\n",
                         JsonEscape(c.seriesId).c_str(),
                         JsonEscape(c.audioLanguage).c_str(),
                         JsonEscape(c.subtitleLanguage).c_str(),
                         c.subtitleForced ? 1 : 0, c.subtitlesOff ? 1 : 0,
                         (i + 1 < profile.seriesTracks.size()) ? "," : "");
        }
        std::fprintf(fp, "      ],\n");

        std::fprintf(fp, "      \"services\": [\n");
        for (size_t i = 0; i < profile.services.size(); ++i) {
            const WatchService& service = profile.services[i];
            std::fprintf(fp,
                         "        { \"id\": %d, \"name\": \"%s\", "
                         "\"logoPath\": \"%s\" }%s\n",
                         service.id, JsonEscape(service.name).c_str(),
                         JsonEscape(service.logoPath).c_str(),
                         (i + 1 < profile.services.size()) ? "," : "");
        }
        std::fprintf(fp, "      ],\n");

        std::fprintf(fp, "      \"servers\": [\n");
        for (size_t i = 0; i < profile.servers.size(); ++i) {
            WriteServer(fp, profile.servers[i], "        ",
                        i + 1 == profile.servers.size());
        }
        std::fprintf(fp, "      ]\n");
        std::fprintf(fp, "    }%s\n", (p + 1 < profiles.size()) ? "," : "");
    }
    std::fprintf(fp, "  ]\n}\n");
    std::fclose(fp);
}

void ReadOnce()
{
    if (g_read) return;
    g_read = true;

    const std::string text = ReadWholeFile(ProfilePath());
    if (!text.empty()) {
        JsonDoc doc(text);
        if (doc.valid()) {
            for (const JsonValue& entry : doc["profiles"].items()) {
                Profile profile;
                profile.name    = entry.str("name");
                profile.face    = entry["face"].asInt(0);
                profile.tint    = entry["tint"].asInt(0);
                profile.region  = entry.str("region");
                profile.tmdbKey = entry.str("tmdbKey");
                // A profile written before these moved here has none of
                // them, and the defaults are what it was already using.
                profile.playbackSet = entry["playbackHeight"].asInt(-1) >= 0;
                profile.playbackHeight =
                    entry["playbackHeight"].asInt(BJ_DEFAULT_PLAYBACK_HEIGHT);
                profile.videoBitrate = entry["videoBitrate"].asInt(0);
                profile.maxFramerate = entry["maxFramerate"].asInt(0);
                profile.audioBitrate = entry["audioBitrate"].asInt(192);
                profile.videoAudioWhenLocked =
                    entry["videoAudioWhenLocked"].asInt(0) != 0;
                profile.autoplayNext = entry["autoplayNext"].asInt(1) != 0;
                for (const JsonValue& node : entry["seriesTracks"].items()) {
                    TrackChoice choice;
                    choice.seriesId         = node.str("series");
                    choice.audioLanguage    = node.str("audio");
                    choice.subtitleLanguage = node.str("subtitle");
                    choice.subtitleForced   = node["forced"].asInt(0) != 0;
                    choice.subtitlesOff     = node["off"].asInt(0) != 0;
                    if (!choice.seriesId.empty() &&
                        profile.seriesTracks.size() < Profile::kMaxSeriesTracks) {
                        profile.seriesTracks.push_back(choice);
                    }
                }

                for (const JsonValue& node : entry["services"].items()) {
                    WatchService service;
                    service.id       = node["id"].asInt(0);
                    service.name     = node.str("name");
                    service.logoPath = node.str("logoPath");
                    if (service.id != 0) profile.services.push_back(service);
                }
                for (const JsonValue& node : entry["servers"].items()) {
                    JfSavedServer server = ServerFrom(node);
                    if (!server.url.empty()) profile.servers.push_back(server);
                }
                g_profiles.push_back(profile);
            }
        }
    }

    if (g_profiles.empty()) {
        // Either a first run or an upgrade. Whatever servers.json holds
        // becomes the one profile, so nobody sets up again what they already
        // set up once.
        Profile profile;
        const std::string legacy = ReadWholeFile(LegacyServersPath());
        if (!legacy.empty()) {
            JsonDoc doc(legacy);
            if (doc.valid()) {
                for (const JsonValue& node : doc["servers"].items()) {
                    JfSavedServer server = ServerFrom(node);
                    if (!server.url.empty()) profile.servers.push_back(server);
                }
            }
            LOGF("[profile] carried %lu server(s) over from servers.json",
                 (unsigned long)profile.servers.size());
        }
        g_profiles.push_back(profile);
        if (!profile.servers.empty()) WriteAll(g_profiles);
    }
}

}  // namespace

namespace Profiles {

const std::vector<Profile>& All()
{
    ReadOnce();
    return g_profiles;
}

const Profile& Current()
{
    ReadOnce();
    return g_profiles.front();
}

void Update(void (*change)(Profile&, void*), void* context)
{
    ReadOnce();
    if (!change) return;
    change(g_profiles.front(), context);
    WriteAll(g_profiles);
}

void Replace(const Profile& profile)
{
    ReadOnce();
    g_profiles.front() = profile;
    WriteAll(g_profiles);
}

void Forget()
{
    g_profiles.clear();
    g_read = false;
}

}  // namespace Profiles
