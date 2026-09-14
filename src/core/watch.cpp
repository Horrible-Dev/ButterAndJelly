// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/watch.h"

#include "core/http.h"
#include "core/json.h"
#include "core/log.h"
#include "core/seerr.h"
#include "core/text.h"

#include <cstdlib>

namespace {

// Every tier TMDB names, in the order a viewer cares about them. Seerr
// passes on two of these; asking TMDB directly gets all five.
struct TierKey { const char* key; WatchTier tier; };
const TierKey kTiers[] = {
    { "flatrate", WatchTier::Flatrate },
    { "free",     WatchTier::Free     },
    { "ads",      WatchTier::Ads      },
    { "rent",     WatchTier::Rent     },
    { "buy",      WatchTier::Buy      },
};
constexpr int kTierCount = (int)(sizeof(kTiers) / sizeof(kTiers[0]));

WatchProvider ProviderFrom(const JsonValue& node)
{
    WatchProvider provider;
    // TMDB spells these with underscores and Seerr in camel case, and a
    // missing key reads as zero either way, so both are tried.
    provider.id = node["provider_id"].asInt(node["id"].asInt(0));
    provider.name = node.str("provider_name");
    if (provider.name.empty()) provider.name = node.str("name");
    provider.logoPath = node.str("logo_path");
    if (provider.logoPath.empty()) provider.logoPath = node.str("logoPath");
    provider.priority = node["display_priority"].asInt(
        node["displayPriority"].asInt(999));
    return provider;
}

void ReadOffers(const JsonValue& region, WatchAvailability& out)
{
    out.link = region.str("link");
    for (int t = 0; t < kTierCount; ++t) {
        for (const JsonValue& node : region[kTiers[t].key].items()) {
            WatchOffer offer;
            offer.tier     = kTiers[t].tier;
            offer.provider = ProviderFrom(node);
            if (offer.provider.id != 0) out.offers.push_back(offer);
        }
    }
}

}  // namespace

void WatchClient::configure(SeerrClient* seerr, const std::string& tmdbKey,
                            const std::string& region)
{
    seerr_   = seerr;
    tmdbKey_ = tmdbKey;
    region_  = region;
}

bool WatchClient::configured() const
{
    if (region_.empty()) return false;
    if (!tmdbKey_.empty()) return true;
    return seerr_ != nullptr && seerr_->configured();
}

std::string WatchClient::tmdbUrl(const std::string& path) const
{
    return "https://api.themoviedb.org/3" + path +
           (path.find('?') == std::string::npos ? "?" : "&") +
           "api_key=" + Http::UrlEncode(tmdbKey_);
}

bool WatchClient::providers(std::vector<WatchProvider>& out, std::string& error)
{
    out.clear();
    if (region_.empty()) { error = "No region chosen"; return false; }

    if (!tmdbKey_.empty()) {
        const HttpResponse r = Http::Get(
            tmdbUrl("/watch/providers/movie?watch_region=" +
                    Http::UrlEncode(region_)));
        if (!r.ok()) {
            error = r.error.empty() ? "TMDB would not answer" : r.error;
            return false;
        }
        JsonDoc doc(r.body);
        for (const JsonValue& node : doc["results"].items()) {
            const WatchProvider provider = ProviderFrom(node);
            if (provider.id != 0) out.push_back(provider);
        }
        LOGF("[watch] %lu provider(s) for %s from TMDB",
             (unsigned long)out.size(), region_.c_str());
        return true;
    }

    if (!seerr_) { error = "Nothing to ask"; return false; }
    return seerr_->watchProviders("movies", region_, out, error);
}

bool WatchClient::regions(std::vector<WatchRegion>& out, std::string& error)
{
    out.clear();
    if (!tmdbKey_.empty()) {
        const HttpResponse r = Http::Get(tmdbUrl("/watch/providers/regions"));
        if (!r.ok()) {
            error = r.error.empty() ? "TMDB would not answer" : r.error;
            return false;
        }
        JsonDoc doc(r.body);
        for (const JsonValue& node : doc["results"].items()) {
            WatchRegion region;
            region.code = node.str("iso_3166_1");
            region.name = node.str("english_name");
            if (region.name.empty()) region.name = node.str("native_name");
            if (!region.code.empty()) out.push_back(region);
        }
        return true;
    }

    if (!seerr_) { error = "Nothing to ask"; return false; }
    return seerr_->watchRegions(out, error);
}

bool WatchClient::availability(const std::string& mediaType,
                               const std::string& tmdbId,
                               WatchAvailability& out, std::string& error)
{
    out = WatchAvailability();
    if (tmdbId.empty()) { error = "Nothing to look up"; return false; }
    if (region_.empty()) { error = "No region chosen"; return false; }

    const std::string kind = (mediaType == "tv") ? "tv" : "movie";

    if (!tmdbKey_.empty()) {
        const HttpResponse r =
            Http::Get(tmdbUrl("/" + kind + "/" + tmdbId + "/watch/providers"));
        if (!r.ok()) {
            error = r.error.empty() ? "TMDB would not answer" : r.error;
            return false;
        }
        JsonDoc doc(r.body);
        const JsonValue region = doc["results"][region_.c_str()];
        if (region.valid()) ReadOffers(region, out);
        out.asked = true;
        LOGV("[watch] %s %s in %s: %lu offer(s)", kind.c_str(), tmdbId.c_str(),
             region_.c_str(), (unsigned long)out.offers.size());
        return true;
    }

    if (!seerr_) { error = "Nothing to ask"; return false; }
    return seerr_->watchAvailability(kind, tmdbId, region_, out, error);
}

bool WatchClient::search(const std::string& query, int posterWidth,
                         std::vector<JfItem>& out, std::string& error)
{
    out.clear();
    if (tmdbKey_.empty()) { error = "No TMDB key"; return false; }

    const HttpResponse r = Http::Get(
        tmdbUrl("/search/multi?include_adult=false&query=" +
                Http::UrlEncode(query)));
    if (!r.ok()) {
        error = r.error.empty() ? "TMDB would not answer" : r.error;
        return false;
    }

    JsonDoc doc(r.body);
    for (const JsonValue& node : doc["results"].items()) {
        const std::string kind = node.str("media_type");
        if (kind != "movie" && kind != "tv") continue;   // people are not titles
        const int tmdbId = node["id"].asInt(0);
        if (tmdbId <= 0) continue;

        JfItem item;
        // The same source and the same id shape a request server would have
        // produced, so the detail page, the artwork and the grouping all
        // work without knowing which of the two answered.
        item.source = MediaSource::Seerr;
        item.id     = SeerrItemId(kind, tmdbId);
        item.tmdbId = bj::ToString(tmdbId);
        item.type   = (kind == "movie") ? "Movie" : "Series";
        item.name   = (kind == "movie") ? node.str("title") : node.str("name");
        item.overview        = node.str("overview");
        item.communityRating = node["vote_average"].asDouble(0.0);

        const std::string date = (kind == "movie") ? node.str("release_date")
                                                   : node.str("first_air_date");
        if (date.size() >= 4) {
            item.productionYear = (int)bj::ParseDigits(date.substr(0, 4));
        }

        const std::string poster = node.str("poster_path");
        if (!poster.empty()) {
            const char* size = "w342";
            if      (posterWidth > 500) size = "w780";
            else if (posterWidth > 342) size = "w500";
            else if (posterWidth <= 154) size = "w154";
            else if (posterWidth <= 185) size = "w185";
            item.artUrl = std::string("https://image.tmdb.org/t/p/") + size +
                          poster;
        }

        if (!item.name.empty()) out.push_back(item);
    }
    LOGF("[watch] TMDB search \"%s\": %lu result(s)", query.c_str(),
         (unsigned long)out.size());
    return true;
}

namespace {

// One TMDB record, in the shape the grid draws. Shared by the search, the
// recommendations and the detail fetch, which all hand back the same fields
// under the same names.
JfItem ItemFromTmdb(const JsonValue& node, const std::string& kindHint,
                    int posterWidth)
{
    JfItem item;
    std::string kind = node.str("media_type");
    if (kind != "movie" && kind != "tv") kind = kindHint;

    const int tmdbId = node["id"].asInt(0);
    item.source = MediaSource::Seerr;
    item.id     = SeerrItemId(kind, tmdbId);
    item.tmdbId = bj::ToString(tmdbId);
    item.type   = (kind == "movie") ? "Movie" : "Series";
    item.name   = (kind == "movie") ? node.str("title") : node.str("name");
    item.overview        = node.str("overview");
    item.communityRating = node["vote_average"].asDouble(0.0);
    item.tagline         = node.str("tagline");

    const std::string date = (kind == "movie") ? node.str("release_date")
                                               : node.str("first_air_date");
    if (date.size() >= 4) {
        item.productionYear = (int)bj::ParseDigits(date.substr(0, 4));
    }

    const std::string poster = node.str("poster_path");
    if (!poster.empty()) {
        const char* size = "w342";
        if      (posterWidth > 500) size = "w780";
        else if (posterWidth > 342) size = "w500";
        else if (posterWidth <= 154) size = "w154";
        else if (posterWidth <= 185) size = "w185";
        item.artUrl = std::string("https://image.tmdb.org/t/p/") + size + poster;
    }
    return item;
}

}  // namespace

bool WatchClient::title(const std::string& mediaType, const std::string& tmdbId,
                        int posterWidth, JfItem& out, std::string& error)
{
    if (tmdbKey_.empty()) { error = "No TMDB key"; return false; }
    const std::string kind = (mediaType == "tv") ? "tv" : "movie";

    const HttpResponse r = Http::Get(
        tmdbUrl("/" + kind + "/" + tmdbId + "?append_to_response=credits"));
    if (!r.ok()) {
        error = r.error.empty() ? "TMDB would not answer" : r.error;
        return false;
    }

    JsonDoc doc(r.body);
    const JsonValue node = doc.root();
    out = ItemFromTmdb(node, kind, posterWidth);

    std::string joined;
    for (const JsonValue& genre : node["genres"].items()) {
        const std::string name = genre.str("name");
        if (name.empty()) continue;
        if (!joined.empty()) joined += ", ";
        joined += name;
    }
    out.genres = joined;

    joined.clear();
    const JsonValue studios = (kind == "movie") ? node["production_companies"]
                                                : node["networks"];
    for (const JsonValue& studio : studios.items()) {
        const std::string name = studio.str("name");
        if (name.empty()) continue;
        if (!joined.empty()) joined += ", ";
        joined += name;
        if (joined.size() > 60) break;
    }
    out.studios = joined;

    int minutes = node["runtime"].asInt(0);
    if (minutes <= 0) {
        const JsonValue runs = node["episode_run_time"];
        if (runs.size() > 0) minutes = runs.at(0).asInt(0);
    }
    if (minutes > 0) out.runTimeTicks = (int64_t)minutes * 60LL * 10000000LL;

    for (const JsonValue& who : node["credits"]["cast"].items()) {
        JfPerson person;
        person.name = who.str("name");
        if (person.name.empty()) continue;
        const std::string profile = who.str("profile_path");
        if (profile.empty()) continue;   // a grid of blanks is not a cast
        person.role       = who.str("character");
        person.type       = "Actor";
        person.id         = "tmdbperson" + bj::ToString(who["id"].asInt(0));
        person.primaryTag = "profile";
        person.imageUrl   = "https://image.tmdb.org/t/p/w185" + profile;
        out.people.push_back(person);
        if (out.people.size() >= 20) break;
    }
    return true;
}

bool WatchClient::recommendations(const std::string& mediaType,
                                  const std::string& tmdbId, int posterWidth,
                                  std::vector<JfItem>& out, std::string& error)
{
    out.clear();
    if (tmdbKey_.empty()) { error = "No TMDB key"; return false; }
    const std::string kind = (mediaType == "tv") ? "tv" : "movie";

    const HttpResponse r =
        Http::Get(tmdbUrl("/" + kind + "/" + tmdbId + "/recommendations"));
    if (!r.ok()) {
        error = r.error.empty() ? "TMDB would not answer" : r.error;
        return false;
    }

    JsonDoc doc(r.body);
    for (const JsonValue& node : doc["results"].items()) {
        JfItem item = ItemFromTmdb(node, kind, posterWidth);
        if (!item.name.empty()) out.push_back(item);
        if (out.size() >= 20) break;
    }
    return true;
}
