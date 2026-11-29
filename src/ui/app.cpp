// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/app.h"

#include "ui/icons.h"

#include "core/http.h"
#include "core/log.h"
#include "core/platform.h"
#include "core/profile.h"
#include "ui/image_load.h"
#include "core/text.h"


#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace {

constexpr int kSidebarWidthMax = 300;
constexpr int kSidebarDrawerMax = 420;
// How far in from the left edge a drag counts as reaching for the drawer.
constexpr int kEdgeSwipePx = 28;
constexpr int kSidebarWidthMin = 190;
constexpr int kTopBarHeight = 74;
constexpr int kHintBarHeight = 56;
constexpr int kGridColumns  = 4;
// Each shelf is a request, so this caps how many a home screen costs.
constexpr int kHomeShelfMax   = 4;
constexpr int kHomeShelfItems = 12;
// The strip at the foot of the sidebar that says what is playing.
constexpr int kMiniPlayerHeight = 88;

// Past any row number a home screen could use.
constexpr int kShelfCast    = 9001;
constexpr int kShelfSimilar = 9002;

// How a decoded frame reaches the screen. _XENON first: _XBOX is both Xboxes.
#if defined(_XENON)
constexpr Uint32     kVideoYuvFormat  = SDL_PIXELFORMAT_IYUV;
constexpr bool       kPreferYuvUpload = true;
constexpr Uint32     kVideoRgbFormat  = SDL_PIXELFORMAT_ARGB8888;
constexpr PixelOrder kVideoPixelOrder = PixelOrder::Argb;
#elif defined(_XBOX)
// YUY2, converted by the NV2A while sampling. Packing costs a byte shuffle
// instead of a color conversion and halves the upload. See PackNv12ToYuy2.
#define BJ_VIDEO_YUY2 1
constexpr Uint32     kVideoYuvFormat  = SDL_PIXELFORMAT_IYUV;
constexpr bool       kPreferYuvUpload = false;
constexpr Uint32     kVideoRgbFormat  = SDL_PIXELFORMAT_YUY2;
constexpr PixelOrder kVideoPixelOrder = PixelOrder::Bgra;
#else
constexpr Uint32     kVideoYuvFormat  = SDL_PIXELFORMAT_IYUV;
constexpr bool       kPreferYuvUpload = false;
constexpr Uint32     kVideoRgbFormat  = SDL_PIXELFORMAT_RGBA32;
constexpr PixelOrder kVideoPixelOrder = PixelOrder::Rgba;
#endif

// SDL accepts a YUV format it does not list and converts on the CPU, which
// is slower than doing it here.
bool RendererTakesYuv(SDL_Renderer* renderer)
{
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(renderer, &info) != 0) return false;
    for (Uint32 i = 0; i < info.num_texture_formats; ++i) {
        if (info.texture_formats[i] == kVideoYuvFormat) return true;
    }
    return false;
}

// The Wii U converts color on the CPU and cannot hold 720p in the frame
// budget; the 360 converts on the GPU and can.
#if defined(__WIIU__)
constexpr int kPlaybackMaxHeight = 480;
#elif defined(_XENON)
constexpr int kPlaybackMaxHeight = 720;
#elif defined(_XBOX)
constexpr int kPlaybackMaxHeight = 480;
#else
// Not a console. 0 asks the server for the source as it is.
constexpr int kPlaybackMaxHeight = 0;
#endif

// What the Quality row steps through. 0 means no ceiling at all.
#if defined(__WIIU__) || (defined(_XBOX) && !defined(_XENON))
constexpr int kQualitySteps[] = { 480, 360, 240 };
#elif defined(_XENON)
constexpr int kQualitySteps[] = { 720, 480, 360 };
#else
constexpr int kQualitySteps[] = { 0, 1080, 720, 480 };
#endif
constexpr int kQualityStepCount =
    (int)(sizeof(kQualitySteps) / sizeof(kQualitySteps[0]));


// kbit/s. 0 follows the height.
constexpr int kVideoBitrateSteps[] = { 0, 1500, 2500, 4000, 8000, 16000 };
constexpr int kVideoBitrateStepCount =
    (int)(sizeof(kVideoBitrateSteps) / sizeof(kVideoBitrateSteps[0]));

constexpr int kAudioBitrateSteps[] = { 128, 192, 256, 320 };
constexpr int kAudioBitrateStepCount =
    (int)(sizeof(kAudioBitrateSteps) / sizeof(kAudioBitrateSteps[0]));

// 0 means the source's own rate.
constexpr int kFramerateSteps[] = { 0, 24, 30, 60 };
constexpr int kFramerateStepCount =
    (int)(sizeof(kFramerateSteps) / sizeof(kFramerateSteps[0]));

std::string VideoBitrateLabel(int kbps)
{
    if (kbps <= 0) return "automatic, from the quality";
    return bj::ToString(kbps / 1000) + "." +
           bj::ToString((kbps % 1000) / 100) + " Mbit/s";
}

std::string FramerateLabel(int fps)
{
    return fps <= 0 ? "whatever the source runs at"
                    : bj::ToString(fps) + " fps";
}

const char* AudioFormatLabel(Settings::AudioFormat format)
{
    switch (format) {
        case Settings::AudioFormat::Aac: return "AAC";
        case Settings::AudioFormat::Mp3: return "MP3";
        default: break;
    }
    return BJ_AUDIO_AAC ? "automatic, AAC where the source has it"
                        : "automatic, MP3";
}

// The playback page in one line, for the row that opens it. The labels
// above are written to stand alone, and three of them do not fit.
std::string PlaybackSummary(const Profile& profile, Settings::AudioFormat audio)
{
    std::string out = profile.videoBitrate <= 0
                    ? std::string("automatic bitrate")
                    : VideoBitrateLabel(profile.videoBitrate);
    out += ", ";
    out += profile.maxFramerate <= 0 ? std::string("source frame rate")
                                     : FramerateLabel(profile.maxFramerate);
    out += ", ";
    out += (audio == Settings::AudioFormat::Aac) ? "AAC"
         : (audio == Settings::AudioFormat::Mp3) ? "MP3"
                                                 : "automatic audio";
    out += " at " + bj::ToString(profile.audioBitrate) + " kbit/s";
    return out;
}

// Status numbering is the API's own.
constexpr int kRequestPending    = 2;
constexpr int kRequestProcessing = 3;
constexpr int kRequestPartial    = 4;
constexpr int kRequestAvailable  = 5;

const char* RequestStatusLabel(int status)
{
    switch (status) {
        // Processing means approved and handed on, not downloading.
        case kRequestPending:
        case kRequestProcessing: return "Requested";
        case kRequestPartial:    return "Partly available";
        case kRequestAvailable:  return "Available";
        default: break;
    }
    return "";
}

// For listings that mix films and shows.
const char* MediaKindLabel(const JfItem& item)
{
    if (item.type == "Movie")  return "Movie";
    if (item.type == "Series") return "TV Show";
    return "";
}

// Quick Connect codes are short-lived; give up rather than poll forever.
constexpr uint64_t kSignInWindowMs = 5 * 60 * 1000;
constexpr uint64_t kPollIntervalMs = 2000;
// Quiet time before a search goes out.
constexpr uint64_t kSearchQuietMs = 300;

// The consoles have one controller and no keyboard, so their hint labels are
// fixed at compile time.
#if defined(__WIIU__) || defined(_XBOX) || defined(__ORBIS__)
constexpr bool kFixedInputScheme = true;
#else
constexpr bool kFixedInputScheme = false;
#endif

// What B says it does. Up from any page on a phone is Home, and Home is the
// way out; elsewhere it is the sidebar.
#if BJ_HANDHELD
#define BJ_HINT_UP   "$B  Home"
#define BJ_HINT_LIBS "$B  Home"
#define BJ_HINT_ROOT "$B  Quit"
#else
#define BJ_HINT_UP   "$B  Menu"
#define BJ_HINT_LIBS "$B  Libraries"
#define BJ_HINT_ROOT "$B  Menu"
#endif

// The page color at a given opacity, for laying over artwork.
inline Color ShadeOf(int alpha)
{
    Color c = Palette::Background;
    c.a = (Uint8)alpha;
    return c;
}

// The corner every panel, tile and button in this UI is rounded by.
constexpr int kButtonRadius = 8;

// One row of the playlist under the Now Playing transport.
constexpr int kQueueRowHeight = 44;

// One track, and the cover and buttons above the first of them.
constexpr int kTrackRowHeight  = 54;
// Follows the cover size in drawAlbumHeader.
constexpr int kTrackHeaderSize     = 196;
constexpr int kTrackHeaderSizeWide = 256;

// Title, two label lines and the gap to the next row.
constexpr int kHomeRowChrome = 90;

// Fetched a page at a time as the selection nears the end.
constexpr int kLibraryPageSize = 200;

// The sidebar under Seerr. `media` is empty where the endpoint takes no genre.
struct DiscoverMode { const char* path; const char* title; const char* media; };
const DiscoverMode kDiscoverModes[] = {
    { "trending",                                         "Trending",         ""      },
    { "movies",                                           "Popular films",    "movie" },
    { "tv",                                               "Popular shows",    "tv"    },
    { "movies?sortBy=vote_average.desc&voteCountGte=500", "Best rated films", "movie" },
    { "tv?sortBy=vote_average.desc&voteCountGte=200",     "Best rated shows", "tv"    },
    { "movies/upcoming",                                  "Coming soon",      ""      },
    { "tv/upcoming",                                      "New shows",        ""      },
};
constexpr int kDiscoverModeCount =
    (int)(sizeof(kDiscoverModes) / sizeof(kDiscoverModes[0]));

struct RequestFilter { const char* filter; const char* title; };
const RequestFilter kRequestFilters[] = {
    { "all",       "Requested"  },
    { "pending",   "Waiting"    },
    { "available", "Landed"     },
};
constexpr int kRequestFilterCount =
    (int)(sizeof(kRequestFilters) / sizeof(kRequestFilters[0]));


enum class RowShape { Poster, Wide, Square };

RowShape ShapeOf(const HomeRow& row)
{
    bool albums = !row.items.empty();
    for (const JfItem& item : row.items) {
        if (item.type == "Episode") return RowShape::Wide;
        if (item.type != "MusicAlbum") albums = false;
    }
    return albums ? RowShape::Square : RowShape::Poster;
}

int RowTileHeight(const HomeRow& row, int tileWidth)
{
    switch (ShapeOf(row)) {
        case RowShape::Wide:   return (tileWidth * 9) / 16;
        case RowShape::Square: return tileWidth;
        case RowShape::Poster:
        default:               return (tileWidth * 3) / 2;
    }
}

std::string YearText(int year)
{
    if (year <= 0) return "";
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%d", year);
    return buf;
}

// "1h 42m" / "42m" / "" - runtimes read better than raw minutes on a TV.
std::string RuntimeText(int seconds)
{
    if (seconds <= 0) return "";
    const int totalMinutes = seconds / 60;
    const int hours = totalMinutes / 60;
    const int minutes = totalMinutes % 60;
    char buf[32];
    if (hours > 0) std::snprintf(buf, sizeof(buf), "%dh %dm", hours, minutes);
    else           std::snprintf(buf, sizeof(buf), "%dm", minutes);
    return buf;
}


// Nothing here comes from the availability data: JustWatch's terms want
// their own link used, so this opens the service's search instead.
std::string ServiceSearchUrl(const WatchProvider& provider,
                             const std::string& title)
{
    const std::string q = Http::UrlEncode(title);

    // By id: the names are close enough to trip over.
    switch (provider.id) {
        case 8: case 175: case 1796:            // Netflix, Kids, with ads
            return "https://www.netflix.com/search?q=" + q;
        case 9: case 10: case 613:              // Prime Video, the shop, ads
            return "https://www.amazon.com/s?k=" + q + "&i=instant-video";
        case 15:  return "https://www.hulu.com/search?q=" + q;
        case 337: case 508:                     // Disney Plus, DisneyNOW
            return "https://www.disneyplus.com/search?q=" + q;
        case 2: case 350:                       // Apple TV store and channel
            return "https://tv.apple.com/search?term=" + q;
        case 1899: case 384:                    // Max, and HBO Max before it
            return "https://play.max.com/search?q=" + q;
        case 531: case 2303: case 2616:         // Paramount Plus, both tiers
            return "https://www.paramountplus.com/search/" + q;
        case 386: case 387:                     // Peacock
            return "https://www.peacocktv.com/search?q=" + q;
        case 283: return "https://www.crunchyroll.com/search?q=" + q;
        case 257: return "https://www.fubo.tv/welcome/search?q=" + q;
        case 2383: return "https://www.philo.com/search/" + q;
        case 73:  return "https://tubitv.com/search/" + q;
        case 300: return "https://pluto.tv/en/search/details?query=" + q;
        case 192: case 188: case 235: case 2528:   // YouTube and its tiers
            return "https://www.youtube.com/results?search_query=" + q;
        case 3:   return "https://play.google.com/store/search?q=" + q +
                         "&c=movies";
        case 7: case 332: case 60:              // Fandango at Home, and free
            return "https://www.fandangoathome.com/search?q=" + q;
        case 191: return "https://www.kanopy.com/en/search?query=" + q;
        case 212: return "https://www.hoopladigital.com/search?q=" + q +
                         "&kind=MOVIE";
        case 538: return "https://watch.plex.tv/search?q=" + q;
        case 11:  return "https://mubi.com/en/search/films?query=" + q;
        case 526: case 80:                      // AMC Plus, AMC
            return "https://www.amcplus.com/search?q=" + q;
        case 99:  return "https://www.shudder.com/search?q=" + q;
        case 151: return "https://www.britbox.com/us/search/" + q;
        case 43:  return "https://www.starz.com/us/en/search?q=" + q;
        case 1957: return "https://www.cineverse.com/search?q=" + q;
        case 2409: return "https://fawesome.tv/search?q=" + q;
        default:  break;
    }
    // Caller falls back to the JustWatch page rather than guess a URL.
    return "";
}


// A caret walks characters, not bytes: a continuation byte is the middle of
// a letter and stopping there splits it.
size_t Utf8Prev(const std::string& text, size_t at)
{
    if (at == 0) return 0;
    --at;
    while (at > 0 && ((unsigned char)text[at] & 0xC0) == 0x80) --at;
    return at;
}

size_t Utf8Next(const std::string& text, size_t at)
{
    if (at >= text.size()) return text.size();
    ++at;
    while (at < text.size() && ((unsigned char)text[at] & 0xC0) == 0x80) ++at;
    return at;
}

// Derived from the id, so a record keeps its color between draws.
Color TintFor(const std::string& seed)
{
    uint32_t hash = 2166136261u;
    for (char ch : seed) {
        hash ^= (uint8_t)ch;
        hash *= 16777619u;
    }
    // Dark and desaturated: this sits behind white text.
    const Uint8 r = (Uint8)(40 + (hash & 0x3F));
    const Uint8 g = (Uint8)(40 + ((hash >> 8) & 0x3F));
    const Uint8 b = (Uint8)(56 + ((hash >> 16) & 0x3F));
    return Color{ r, g, b };
}

std::string InitialsOf(const std::string& name)
{
    std::string out;
    bool atStart = true;
    for (char ch : name) {
        if (ch == ' ' || ch == '-' || ch == '_') { atStart = true; continue; }
        // Skip anything not plain ASCII: one byte of a UTF-8 sequence drawn
        // on its own is a broken glyph.
        if (atStart && (unsigned char)ch < 0x80) {
            out += (char)((ch >= 'a' && ch <= 'z') ? ch - 'a' + 'A' : ch);
            if (out.size() >= 2) break;
        }
        atStart = false;
    }
    return out;
}

// A track, wherever it came from: an album, a playlist or a search.
bool IsTrack(const JfItem& item)
{
    return item.type == "Audio" || item.type == "MusicVideo";
}

// Indexed by the sidebar entry's mode.
const char* const kMusicSections[] = { "Albums", "Artists", "Genres",
                                       "Playlists", "Songs" };
constexpr int kMusicSectionCount = 5;

// Music libraries open on albums rather than every track.
std::string DefaultItemTypesFor(const std::string& collectionType)
{
    if (collectionType == "music")  return "MusicAlbum";
    if (collectionType == "movies") return "Movie";
    if (collectionType == "tvshows") return "Series";
    return "";   // let the server decide
}

}  // namespace

// ------------------------------------------------------------- lifecycle

App::App() = default;

App::~App()
{
    shutdown();
}

bool App::init(SDL_Window* window, SDL_Renderer* renderer)
{
    window_ = window;
    sdl_    = renderer;

    fontDir_ = Platform::AssetDir() + "/fonts";
    if (!render_.init(renderer, fontDir_)) {
        errorLine_ = "Could not load fonts from " + fontDir_;
        LOGF("[ui] %s", errorLine_.c_str());
        return false;
    }
    LOGF("[ui] fonts loaded from %s", fontDir_.c_str());

    // Optional: the service tabs only appear when this finds a server.
    seerr_.loadConfig();
    applyStreamPrefs();
    Log::SetVerbose(settings_.diagnostics);

    loadIcons();

    if (!render_.setUiIconFont(fontDir_ + "/MaterialIcons-Regular.ttf")) {
        LOGF("[ui] no interface icon font; buttons fall back to their words");
    }

    // Optional: the hint bar falls back to words.
    if (!SchemeIsTouch(inputScheme_) &&
        render_.setIconFont(fontDir_ + "/" + HintFontFile(inputScheme_))) {
        LOGV("[ui] input glyphs: %s", HintFontFile(inputScheme_));
    }

    art_ = std::unique_ptr<ArtCache>(new ArtCache(renderer, client_, pool_));

#ifdef __WIIU__
    // Falling back to the CPU path costs about 25ms a frame. A shader on the
    // SD card wins, so one can be tried without reinstalling.
    std::string gx2Error;
    const std::string overrideShader = Platform::DataDir() + "/shader.gsh";
    const std::string shaderPath = Platform::FileExists(overrideShader)
                                 ? overrideShader
                                 : Platform::AssetDir() + "/shaders/nv12.gsh";
    LOGV("[gx2] shader: %s", shaderPath.c_str());
    gx2Ready_ = gx2Video_.init(shaderPath, gx2Error);
    if (!gx2Ready_) LOGF("[gx2] unavailable, using the CPU path: %s", gx2Error.c_str());
#endif

    updateLayoutSize();
    LOGF("[ui] drawing at %dx%d, %s pixels per unit", logicalW_, logicalH_,
         bj::ToString(render_.pixelScale(), 2).c_str());

    startup();
    return true;
}

void App::shutdown()
{
    stopPlayback();

    // The console does not give an app long to quit, and a slow download
    // would outlast it.
    Http::RequestAbort();

    // Order matters: stop the workers before the textures they feed go away.
    pool_.shutdown();
    art_.reset();
    render_.shutdown();
}

// Carries the playback answers over for a profile written before they lived
// there, so nobody has to pick them again.
void MovePlaybackIn(Profile& profile, void* context)
{
    const Settings* from = (const Settings*)context;
    profile.playbackHeight       = from->playbackHeight;
    profile.videoBitrate         = from->videoBitrate;
    profile.maxFramerate         = from->maxFramerate;
    profile.audioBitrate         = from->audioBitrate;
    profile.videoAudioWhenLocked = from->videoAudioWhenLocked;
    profile.playbackSet          = true;
}

void App::setSettings(const Settings& settings)
{
    settings_ = settings;
    if (!Profiles::Current().playbackSet) {
        Profiles::Update(MovePlaybackIn, (void*)&settings_);
    }
}

void App::toast(const std::string& message)
{
    toastText_    = message;
    toastUntilMs_ = Platform::NowMs() + 2600;
}

bool App::writeScreenshot(const std::string& path)
{
    int w = 0, h = 0;
    if (SDL_GetRendererOutputSize(sdl_, &w, &h) != 0 || w <= 0 || h <= 0) return false;

    SDL_Surface* shot = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    if (!shot) return false;

    // Must run after draw() and before the present, while the target still
    // holds this frame's pixels.
    if (SDL_RenderReadPixels(sdl_, nullptr, SDL_PIXELFORMAT_ARGB8888,
                             shot->pixels, shot->pitch) != 0) {
        SDL_FreeSurface(shot);
        return false;
    }

    const bool ok = Image::SavePng(shot, path);
    SDL_FreeSurface(shot);
    return ok;
}

void App::saveScreenshot()
{
#ifdef __WIIU__
    // SDL_RenderReadPixels reads the tiled GX2 buffer as linear and returns
    // rubbish. Aroma's screenshot plugin untiles properly.
    toast("Use the screenshot plugin (writes to sd:/wiiu/screenshots)");
    LOGF("[shot] declined: GX2 readback is tiled, use Aroma's plugin");
    return;
#else
    const std::string dir = Platform::DataDir() + "/screenshots";
    Platform::MakeDirs(dir);

    // A counter, not a timestamp: the console's clock may not be set.
    char name[64];
    std::snprintf(name, sizeof(name), "/shot-%03d.png", ++screenshotCounter_);

    const bool ok = writeScreenshot(dir + name);
    toast(ok ? ("Saved " + std::string(name + 1)) : "Screenshot failed");
#endif
}

namespace {

// Applied inside Profiles::Update, which is the only place that writes.
// One playback field at a time, so a change still goes through the single
// place that writes the file.
struct PlaybackEdit { int Profile::*number; bool Profile::*flag; int value; };

void ApplyPlaybackEdit(Profile& profile, void* context)
{
    PlaybackEdit* edit = (PlaybackEdit*)context;
    if (edit->number) profile.*(edit->number) = edit->value;
    if (edit->flag)   profile.*(edit->flag)   = (edit->value != 0);
}

// One series' tracks to the front of the list, replacing what it had.
void ApplyTrackChoice(Profile& profile, void* context)
{
    const TrackChoice& choice = *(const TrackChoice*)context;
    std::vector<TrackChoice>& list = profile.seriesTracks;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].seriesId == choice.seriesId) {
            list.erase(list.begin() + (long)i);
            break;
        }
    }
    list.insert(list.begin(), choice);
    if (list.size() > Profile::kMaxSeriesTracks) list.resize(Profile::kMaxSeriesTracks);
}

struct ProfileEdit {
    const std::string*  name;
    const std::string*  region;
    const std::string*  key;
    const WatchService* add;
    const int*          remove;
};

void ApplyProfileEdit(Profile& profile, void* context)
{
    ProfileEdit* edit = (ProfileEdit*)context;
    if (edit->name)   profile.name    = *edit->name;
    if (edit->region) profile.region  = *edit->region;
    if (edit->key)    profile.tmdbKey = *edit->key;
    if (edit->add) {
        bool held = false;
        for (size_t i = 0; i < profile.services.size(); ++i) {
            if (profile.services[i].id == edit->add->id) { held = true; break; }
        }
        if (!held) profile.services.push_back(*edit->add);
    }
    if (edit->remove && *edit->remove >= 0 &&
        *edit->remove < (int)profile.services.size()) {
        profile.services.erase(profile.services.begin() + *edit->remove);
    }
}

}  // namespace

// ------------------------------------------------------------------ flow

void App::startup()
{
    screen_     = Screen::Connecting;
    statusLine_ = "Connecting to the network";

    pool_.submit([this] {
        const bool online = Http::Init();

        if (!online) {
            pool_.post([this] {
                errorLine_ = "No network connection.";
                statusLine_ = "Check the console's internet settings";
            });
            return;
        }

        std::vector<JfSavedServer> known = JellyfinClient::savedServers();
        const bool haveSession = client_.loadSession();
        // The network is up; what can take a while now is the server.
        if (haveSession) {
            pool_.post([this, known] {
                savedServers_ = known;   // for the name, ahead of the rest
                statusLine_   = "Reaching " + activeServerName();
            });
        }

        // Upgrading from a build that had no list: the session on disk is
        // proof of a server worth listing, so seed it rather than making
        // somebody set up again what they already set up once.
        if (known.empty() && haveSession) {
            JfSavedServer seeded;
            seeded.url      = client_.serverUrl();
            seeded.userName = client_.userName();
            seeded.endpoints.push_back(seeded.url);
            std::string name, pingError;
            if (client_.ping(name, pingError)) seeded.name = name;
            JellyfinClient::rememberServer(seeded);
            known = JellyfinClient::savedServers();
            LOGF("[auth] carried %s over into the server list",
                 seeded.url.c_str());
        }
        LOGF("[auth] %lu server(s) set up", (unsigned long)known.size());

        // Straight into the library when the last session is still good.
        // Anyone with two servers can switch from the sidebar, and a session
        // the server has dropped lands on the list instead of failing later
        // on a page that then looks empty.
        const bool resume = haveSession && client_.sessionValid();
        if (haveSession && !resume) {
            LOGF("[auth] saved session for %s is no longer accepted",
                 client_.serverUrl().c_str());
            client_.releaseSession();
        }

        pool_.post([this, known, resume] {
            savedServers_ = known;
            serversRow_   = 0;
            statusLine_.clear();
            if (resume) {
                LOGF("[auth] carrying on as %s", client_.userName().c_str());
                loadLibraries();
                return;
            }
            screen_ = Screen::Servers;
            startDiscovery();
        });
    });
}

// ----------------------------------------------------- servers and set-up

namespace {

// Servers listed in DataDir()/server.txt, one base URL per line, for when
// broadcast does not reach.
std::vector<JfServer> ReadServerOverrides()
{
    std::vector<JfServer> out;

    // Beside the settings first, then beside the executable. The 360's data
    // directory is a cache device the debug bridge cannot write to.
    const std::string candidates[] = {
        Platform::DataDir()  + "/server.txt",
        Platform::AssetDir() + "/server.txt",
    };

    FILE* fp = nullptr;
    for (const std::string& candidate : candidates) {
        fp = std::fopen(Platform::NativePath(candidate).c_str(), "r");
        if (fp) break;
    }
    if (!fp) return out;

    char line[512];
    while (std::fgets(line, sizeof(line), fp)) {
        std::string url(line);
        while (!url.empty() && (url.back() == '\n' || url.back() == '\r' ||
                                url.back() == ' '  || url.back() == '\t')) {
            url.pop_back();
        }
        while (!url.empty() && (url.front() == ' ' || url.front() == '\t')) {
            url.erase(url.begin());
        }
        if (url.empty() || url[0] == '#') continue;
        if (url.find("://") == std::string::npos) url = "http://" + url;

        JfServer srv;
        srv.name    = "Server from server.txt";
        srv.address = url;
        out.push_back(srv);
    }
    std::fclose(fp);
    return out;
}

std::string HostOf(const std::string& url)
{
    std::string host = url;
    if (host.rfind("http://", 0) == 0)  host = host.substr(7);
    if (host.rfind("https://", 0) == 0) host = host.substr(8);
    while (!host.empty() && host.back() == '/') host.pop_back();
    return host;
}

bool SameAddress(const std::string& a, const std::string& b)
{
    return HostOf(a) == HostOf(b);
}

// Discovery only ever advertises plain HTTP. Asking Jellyfin's TLS port
// first is nearly free on a local network, where a port with nothing behind
// it refuses at once instead of timing out. Only that one pairing is
// guessed at; any other port has no convention to follow.
std::string SecureCandidate(const std::string& advertised)
{
    if (!BJ_HAS_TLS) return "";
    if (advertised.rfind("https://", 0) == 0) return "";
    const std::string host = HostOf(advertised);
    const size_t colon = host.rfind(':');
    if (colon == std::string::npos) return "";
    if (host.compare(colon + 1, std::string::npos, "8096") != 0) return "";
    return "https://" + host.substr(0, colon) + ":8920";
}

bool ProfileHas(const JfSavedServer& profile, const std::string& address)
{
    if (SameAddress(profile.url, address)) return true;
    for (const std::string& endpoint : profile.endpoints) {
        if (SameAddress(endpoint, address)) return true;
    }
    return false;
}

std::string Trimmed(const std::string& text)
{
    std::string out = text;
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    while (!out.empty() && (out.front() == ' ' || out.front() == '\t')) {
        out.erase(out.begin());
    }
    return out;
}

// The drawing, the scrolling and the reveal all read these.
constexpr int kServerRowSaved   = 104;
constexpr int kServerRowFound   = 76;
constexpr int kServerRowHeading = 46;
constexpr int kServerRowPlain   = 72;
constexpr int kServerRowGap     = 12;

}  // namespace

void App::showServers()
{
    if (textEntryOpen()) cancelTextEntry();
    savedServers_ = JellyfinClient::savedServers();
    screen_       = Screen::Servers;
    sheet_        = ServerSheet::None;
    statusLine_.clear();
    errorLine_.clear();

    const std::vector<ServerRow> rows = serverRows();
    if (serversRow_ >= (int)rows.size()) serversRow_ = (int)rows.size() - 1;
    if (serversRow_ < 0) serversRow_ = 0;
    if (!rows.empty() && rows[(size_t)serversRow_].kind == ServerRow::Kind::Heading) {
        serversRow_ = nextServerRow(rows, serversRow_, 1);
    }

    // Every visit: a laptop that has moved house is on another network.
    startDiscovery();
}

void App::startDiscovery()
{
    if (discovering_) return;
    discovering_ = true;

    pool_.submit([this] {
        std::vector<JfServer> found = JellyfinClient::Discover(2500);
        LOGF("[discovery] %lu server(s) answered", (unsigned long)found.size());

        std::vector<JfServer> overrides = ReadServerOverrides();
        for (const JfServer& listed : overrides) {
            bool already = false;
            for (const JfServer& srv : found) {
                if (SameAddress(srv.address, listed.address)) { already = true; break; }
            }
            if (!already) found.insert(found.begin(), listed);
        }

        pool_.post([this, found] {
            servers_     = found;
            discovering_ = false;
            foldInMovedServers();

            // Somebody is waiting on a server that did not answer, and it
            // has just answered from another of its addresses.
            if (!pendingReconnect_.empty()) {
                const std::string waiting = pendingReconnect_;
                pendingReconnect_.clear();
                if (answersElsewhere(waiting)) reconnect(waiting);
            }
        });
    });
}

// A saved server answering discovery from an address it was never saved
// under has moved, most often because a router handed it a new one. Its
// new address joins the old ones, so picking it tries both and keeps the
// session.
void App::foldInMovedServers()
{
    for (const JfServer& srv : servers_) {
        bool moved = false;
        // Already saved under this address, and signed in there: nothing
        // to do. Saved here but signed out is the trace a move used to
        // leave, a second entry for the same machine, and is folded too.
        const JfSavedServer* owner = nullptr;
        for (const JfSavedServer& saved : savedServers_) {
            if (ProfileHas(saved, srv.address)) { owner = &saved; break; }
        }
        if (owner && !owner->userName.empty()) continue;

        for (const JfSavedServer& saved : savedServers_) {
            if (&saved == owner || saved.userName.empty()) continue;
            // By Id. A server saved before Ids were kept goes by its name,
            // and only when somebody was signed in to it: that is the case
            // worth saving a sign in for, and the Id is checked again
            // before any token is sent.
            const bool byId   = !saved.id.empty() && saved.id == srv.id;
            const bool byName = saved.id.empty() && !saved.name.empty() &&
                                saved.name == srv.name;
            if (!byId && !byName) continue;

            JfSavedServer grown = saved;
            grown.endpoints.push_back(srv.address);
            if (owner) {
                for (const std::string& way : owner->endpoints) {
                    if (std::find(grown.endpoints.begin(), grown.endpoints.end(),
                                  way) == grown.endpoints.end()) {
                        grown.endpoints.push_back(way);
                    }
                }
            }
            if (grown.id.empty()) grown.id = srv.id;
            // The duplicate goes first, or remembering would merge into it.
            const std::string ownerUrl = owner ? owner->url : std::string();
            if (!ownerUrl.empty()) JellyfinClient::forgetServer(ownerUrl);
            JellyfinClient::rememberServer(grown);
            LOGF("[servers] %s is now also at %s", saved.title().c_str(),
                 srv.address.c_str());
            moved = true;
            break;
        }
        // The list just changed under the pointers above.
        if (moved) savedServers_ = JellyfinClient::savedServers();
    }
}

bool App::answersElsewhere(const std::string& url) const
{
    for (const JfSavedServer& saved : savedServers_) {
        if (!ProfileHas(saved, url)) continue;
        for (const JfServer& srv : servers_) {
            if (!SameAddress(srv.address, url) && ProfileHas(saved, srv.address)) {
                return true;
            }
        }
        return false;
    }
    return false;
}

void App::reconnect(const std::string& url)
{
    for (const JfSavedServer& saved : savedServers_) {
        if (!ProfileHas(saved, url)) continue;
        // One address is one more try at it, from where it failed.
        if (saved.endpoints.size() < 2) break;
        // Every address it has, with the session carried to whichever
        // answers. The sheet is the Servers screen's. A copy, because
        // showServers reloads the list this points into.
        const JfSavedServer profile = saved;
        showServers();
        connectTo(profile);
        return;
    }
    loadLibraries();
}

std::vector<App::ServerRow> App::serverRows() const
{
    std::vector<ServerRow> rows;

    for (size_t i = 0; i < savedServers_.size(); ++i) {
        const JfSavedServer& saved = savedServers_[i];
        ServerRow row;
        row.kind     = ServerRow::Kind::Saved;
        row.index    = (int)i;
        row.title    = saved.title();
        row.subtitle = HostOf(saved.url);
        if (saved.endpoints.size() > 1) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "  +%d more",
                          (int)saved.endpoints.size() - 1);
            row.subtitle += buf;
        }
        row.note = saved.userName.empty() ? "Not signed in"
                                          : "Signed in as " + saved.userName;
        rows.push_back(row);
    }

    // Only what is not already set up, or the same server reads as two.
    std::vector<ServerRow> found;
    for (size_t i = 0; i < servers_.size(); ++i) {
        bool known = false;
        for (const JfSavedServer& saved : savedServers_) {
            if (ProfileHas(saved, servers_[i].address)) { known = true; break; }
        }
        if (known) continue;

        ServerRow row;
        row.kind     = ServerRow::Kind::Found;
        row.index    = (int)i;
        row.title    = servers_[i].name.empty() ? std::string("Jellyfin")
                                                : servers_[i].name;
        row.subtitle = HostOf(servers_[i].address);
        found.push_back(row);
    }

    if (!found.empty() || discovering_) {
        ServerRow heading;
        heading.kind  = ServerRow::Kind::Heading;
        heading.title = "ON THIS NETWORK";
        heading.note  = discovering_ ? "looking" : "";
        rows.push_back(heading);
        rows.insert(rows.end(), found.begin(), found.end());
    }

    ServerRow add;
    add.kind  = ServerRow::Kind::AddByAddress;
    add.title = "Add by address";
    rows.push_back(add);

    ServerRow gear;
    gear.kind  = ServerRow::Kind::OpenSettings;
    gear.title = "Settings";
    rows.push_back(gear);
    return rows;
}

int App::nextServerRow(const std::vector<ServerRow>& rows, int from,
                       int step) const
{
    for (int at = from + step; at >= 0 && at < (int)rows.size(); at += step) {
        if (rows[(size_t)at].kind != ServerRow::Kind::Heading) return at;
    }
    return from;
}

void App::revealServerRow()
{
    if (serversRow_ < 0) return;
    if ((size_t)serversRow_ >= serversRowTop_.size()) return;
    if (serversViewHeight_ <= 0) return;

    const float top    = (float)serversRowTop_[(size_t)serversRow_];
    const float bottom = top + (float)serversRowHeight_[(size_t)serversRow_];
    if (top < serversScrollPx_) serversScrollPx_ = top;
    if (bottom > serversScrollPx_ + (float)serversViewHeight_) {
        serversScrollPx_ = bottom - (float)serversViewHeight_;
    }
    if (serversScrollPx_ > serversMaxScrollPx_) {
        serversScrollPx_ = serversMaxScrollPx_;
    }
    if (serversScrollPx_ < 0.0f) serversScrollPx_ = 0.0f;
}

void App::drawServers()
{
    const int cx    = logicalW_ / 2;
    const int listW = (logicalW_ - 96 > 760) ? 760 : logicalW_ - 96;
    const int listX = cx - listW / 2;

    render_.drawText(savedServers_.empty() ? "Add a server" : "Servers",
                     cx, 96, FontSize::Huge, Palette::Text, Align::Center);

    int y = 168;
    if (savedServers_.empty()) {
        y += render_.drawTextWrapped(
            "Butter and Jelly plays what is on your own Jellyfin media "
            "server. You will need a server on your network and an account "
            "on it.",
            listX, y, listW, FontSize::Body, Palette::TextDim, 3);
        y += 20;
    }

    const std::vector<ServerRow> rows = serverRows();
    const int count  = (int)rows.size();
    const int bottom = logicalH_ - kHintBarHeight - 12;

    // The found section appears while this screen is already up, and its
    // heading can slide under whatever the focus was on.
    if (serversRow_ >= count) serversRow_ = count - 1;
    if (serversRow_ < 0) serversRow_ = 0;
    if (count > 0 && rows[(size_t)serversRow_].kind == ServerRow::Kind::Heading) {
        serversRow_ = nextServerRow(rows, serversRow_, 1);
    }

    const SDL_Rect clip = { listX - 8, y, listW + 16, bottom - y };
    serversViewHeight_ = clip.h;
    if (serversScrollPx_ > serversMaxScrollPx_) {
        serversScrollPx_ = serversMaxScrollPx_;
    }
    if (serversScrollPx_ < 0.0f) serversScrollPx_ = 0.0f;

    const int origin = y - (int)(serversScrollPx_ + 0.5f);
    y = origin;

    serversRowTop_.assign((size_t)count, 0);
    serversRowHeight_.assign((size_t)count, 0);

    // A sheet takes the input with it, so the list behind one is a picture.
    const bool live = (sheet_ == ServerSheet::None);

    render_.pushClip(clip);
    clipZones(&clip);

    for (int i = 0; i < count; ++i) {
        const ServerRow& row = rows[(size_t)i];
        const bool focused = (i == serversRow_ && live);
        serversRowTop_[(size_t)i] = y - origin;

        if (row.kind == ServerRow::Kind::Heading) {
            serversRowHeight_[(size_t)i] = kServerRowHeading;
            if (y + kServerRowHeading >= clip.y && y <= bottom) {
                render_.drawText(row.title, listX, y + 14, FontSize::Small,
                                 Palette::Accent);
                if (!row.note.empty()) {
                    const int phase = (int)((Platform::NowMs() / 350) % 4);
                    render_.drawText(row.note + std::string(phase, '.'),
                                     listX + listW, y + 14, FontSize::Small,
                                     Palette::TextDim, Align::Right);
                }
            }
            y += kServerRowHeading;
            continue;
        }

        int height = kServerRowPlain;
        if (row.kind == ServerRow::Kind::Saved)      height = kServerRowSaved;
        else if (row.kind == ServerRow::Kind::Found) height = kServerRowFound;
        else if (row.kind == ServerRow::Kind::OpenSettings) height = 62;
        serversRowHeight_[(size_t)i] = height + kServerRowGap;

        if (y + height < clip.y || y > bottom) {
            y += height + kServerRowGap;
            continue;
        }

        const SDL_Rect box = { listX, y, listW, height };
        if (live) noteZone(box, HitZone::Kind::ServerRow, i);

        if (row.kind != ServerRow::Kind::OpenSettings || focused) {
            render_.fillRoundedRect(box, 10, focused ? Palette::PanelHi
                                                     : Palette::Panel);
        }
        if (focused) render_.strokeRect(box, Palette::Accent, 3);

        if (row.kind == ServerRow::Kind::Saved) {
            const JfSavedServer& saved = savedServers_[(size_t)row.index];

            const SDL_Rect mark = { box.x + 14, box.y + 20, 64, 64 };
            const int tintAt = (saved.tint >= 0 &&
                                saved.tint < Palette::kServerTintCount)
                             ? saved.tint : 0;
            const int faceAt = (saved.face >= 0 &&
                                saved.face < Icon::kServerFaceCount)
                             ? saved.face : 0;
            const Palette::ServerTint& tint = Palette::kServerTints[tintAt];
            const int corner = 12;
            render_.fillRoundedRect(mark, corner, tint.from);
            // Between the corners only: a rounded rectangle is full width
            // there, so the ramp lands inside the shape rather than
            // squaring it off.
            render_.fillGradient({ mark.x, mark.y + corner, mark.w,
                                   mark.h - corner * 2 }, tint.to, false, 0, 210);
            render_.drawUiIcon(Icon::kServerFaces[faceAt].glyph,
                               { mark.x + 13, mark.y + 13, mark.w - 26,
                                 mark.h - 26 }, Palette::Text);

            // After the row, so a tap tests it first.
            const int side = 52;
            const SDL_Rect edit = { box.x + listW - side - 16,
                                    box.y + (height - side) / 2, side, side };
            if (live) noteZone(edit, HitZone::Kind::EditServer, row.index);
            if (render_.hasUiIconFont()) {
                render_.drawUiIcon(Icon::Gear,
                                   { edit.x + 12, edit.y + 12, side - 24,
                                     side - 24 },
                                   isPressed(edit) ? Palette::Accent
                                                   : Palette::TextDim);
            } else {
                render_.drawText("Edit", edit.x + side / 2, edit.y + 16,
                                 FontSize::Small, Palette::TextDim,
                                 Align::Center);
            }

            const int textX = mark.x + mark.w + 16;
            const int textW = edit.x - textX - 12;
            render_.drawTextClipped(row.title, textX, box.y + 16, textW,
                                    FontSize::Title, Palette::Text);
            render_.drawTextClipped(row.subtitle, textX, box.y + 52, textW,
                                    FontSize::Small, Palette::TextDim);
            render_.drawTextClipped(
                row.note, textX, box.y + 76, textW, FontSize::Small,
                savedServers_[(size_t)row.index].userName.empty()
                    ? Palette::TextDim : Palette::AccentWarm);
            y += height + kServerRowGap;
            continue;
        }

        if (row.kind == ServerRow::Kind::Found) {
            render_.drawTextClipped(row.title, box.x + 24, box.y + 12,
                                    listW - 100, FontSize::Body,
                                    focused ? Palette::Text : Palette::TextDim);
            render_.drawTextClipped(row.subtitle, box.x + 24, box.y + 42,
                                    listW - 100, FontSize::Small,
                                    Palette::TextDim);
            render_.drawText("Set up", box.x + listW - 24, box.y + 26,
                             FontSize::Small,
                             focused ? Palette::Accent : Palette::TextDim,
                             Align::Right);
            y += height + kServerRowGap;
            continue;
        }

        if (row.kind == ServerRow::Kind::OpenSettings && render_.hasUiIconFont()) {
            const int textWidth = render_.textWidth(row.title, FontSize::Body);
            render_.drawUiIcon(Icon::Gear,
                               { cx - textWidth / 2 - 40, box.y + 18, 26, 26 },
                               focused ? Palette::Text : Palette::TextDim);
        }
        render_.drawText(row.title, cx, box.y + (height - 30) / 2,
                         FontSize::Body,
                         focused ? Palette::Text : Palette::TextDim,
                         Align::Center);
        y += height + kServerRowGap;
    }

    clipZones(nullptr);
    render_.popClip();

    const int content = y - origin;
    serversMaxScrollPx_ = (float)(content > clip.h ? content - clip.h : 0);
    if (serversScrollPx_ > serversMaxScrollPx_) {
        serversScrollPx_ = serversMaxScrollPx_;
    }

    if (live && !errorLine_.empty()) {
        render_.drawTextClipped(errorLine_, cx, bottom - 34, listW,
                                FontSize::Small, Palette::Danger, Align::Center);
    }

    if (!live) drawSheet();
}

void App::handleServersAction(Action action)
{
    if (sheet_ != ServerSheet::None) { handleSheetAction(action); return; }

    const std::vector<ServerRow> rows = serverRows();
    if (rows.empty()) return;
    if (serversRow_ >= (int)rows.size()) serversRow_ = (int)rows.size() - 1;
    if (serversRow_ < 0) serversRow_ = 0;
    if (rows[(size_t)serversRow_].kind == ServerRow::Kind::Heading) {
        serversRow_ = nextServerRow(rows, serversRow_, 1);
    }

    switch (action) {
        case Action::Up:
            serversRow_ = nextServerRow(rows, serversRow_, -1);
            revealServerRow();
            return;
        case Action::Down:
            serversRow_ = nextServerRow(rows, serversRow_, 1);
            revealServerRow();
            return;
        case Action::Refresh:
            startDiscovery();
            return;
        case Action::Options:
            if (rows[(size_t)serversRow_].kind == ServerRow::Kind::Saved) {
                openEditSheet(rows[(size_t)serversRow_].index);
            }
            return;
        case Action::Accept:
            break;
        default:
            return;
    }

    errorLine_.clear();
    const ServerRow& row = rows[(size_t)serversRow_];
    switch (row.kind) {
        case ServerRow::Kind::Saved:
            connectTo(savedServers_[(size_t)row.index]);
            break;
        case ServerRow::Kind::Found: {
            // Kept, so it survives the broadcast not answering next time.
            JfSavedServer profile;
            profile.url  = servers_[(size_t)row.index].address;
            profile.name = servers_[(size_t)row.index].name;
            // Endpoint order is the order they are tried. url stays what
            // was advertised, so an already saved server is still matched.
            const std::string secure = SecureCandidate(profile.url);
            if (!secure.empty()) profile.endpoints.push_back(secure);
            profile.endpoints.push_back(profile.url);
            connectTo(profile);
            break;
        }
        case ServerRow::Kind::AddByAddress:
            openManualSheet(AddressFor::NewServer, "", ServerSheet::None);
            break;
        case ServerRow::Kind::OpenSettings:
            showSettings(Screen::Servers);
            break;
        default:
            break;
    }
}

// Removing a server takes its session with it, so the next visit starts
// from nothing rather than from a token the server may have already dropped.
void App::forgetSavedServer(int index)
{
    if (index < 0 || index >= (int)savedServers_.size()) return;

    const std::string url = savedServers_[(size_t)index].url;
    JellyfinClient::forgetServer(url);
    savedServers_ = JellyfinClient::savedServers();

    const std::vector<ServerRow> rows = serverRows();
    if (serversRow_ >= (int)rows.size()) serversRow_ = (int)rows.size() - 1;
    if (serversRow_ < 0) serversRow_ = 0;
    toast("Forgot that server");
}

// Tries each of the profile's addresses in turn.
void App::connectTo(const JfSavedServer& profile)
{
    editProfile_ = profile;
    editIndex_   = -1;
    for (size_t i = 0; i < savedServers_.size(); ++i) {
        if (SameAddress(savedServers_[i].url, profile.url)) {
            editIndex_ = (int)i;
            break;
        }
    }

    sheet_            = ServerSheet::SignIn;
    sheetRow_         = 0;
    sheetScrollPx_    = 0.0f;
    signInBusy_       = true;
    signInUser_.clear();
    signInPassword_.clear();
    // Offering Quick Connect for a server that never answered is a lie.
    signInQuickConnect_ = false;
    signInServerName_ = profile.title();
    quickConnectCode_.clear();
    statusLine_       = "Reaching the server";
    errorLine_.clear();

    std::vector<std::string> tries = profile.endpoints;
    if (tries.empty()) tries.push_back(profile.url);
    bool listed = false;
    for (const std::string& url : tries) {
        if (SameAddress(url, profile.url)) { listed = true; break; }
    }
    // The address it was last reached at goes first: on a home network that
    // is the local one, and trying it first is what makes the local one win.
    if (!listed) tries.insert(tries.begin(), profile.url);
    const std::string expectedId = profile.id;

    pool_.submit([this, tries, expectedId] {
        std::string reached, reachedName, lastError;
        for (const std::string& url : tries) {
            client_.setServerUrl(url);
            std::string name, error;
            if (client_.ping(name, error)) {
                reached     = client_.serverUrl();
                reachedName = name;
                break;
            }
            lastError = error;
            LOGF("[servers] %s did not answer: %s", url.c_str(), error.c_str());
        }

        if (reached.empty()) {
            // A machine with no working network times every address out the
            // same way, so say that instead of blaming whichever server was
            // picked.
            const char* fault = Platform::NetworkFault();
            if (fault[0]) {
                pool_.post([this, fault] {
                    signInBusy_ = false;
                    statusLine_.clear();
                    errorLine_  = fault;
                });
                return;
            }
            pool_.post([this, lastError] {
                signInBusy_ = false;
                statusLine_.clear();
                errorLine_  = lastError.empty() ? "Could not reach that server"
                                                : lastError;
            });
            return;
        }

        // A token already on disk for this one, still good, means no sign in
        // at all. Checked rather than assumed: a server that has dropped the
        // session should ask, not fail on the first page.
        bool resumed = client_.loadSessionFor(reached) &&
                       client_.sessionValid();

        // Nothing kept for this address, but the same server was signed in
        // at another: it moved, and its token moved with it. The Id is
        // checked first so a token is never offered to a different server.
        const bool sameServer = expectedId.empty() ||
                                client_.serverId() == expectedId;
        for (size_t i = 0; !resumed && sameServer && i < tries.size(); ++i) {
            if (SameAddress(tries[i], reached)) continue;
            client_.setServerUrl(reached);
            resumed = client_.adoptSessionFrom(tries[i]) &&
                      client_.sessionValid();
        }
        if (!resumed) client_.setServerUrl(reached);
        const bool quick   = resumed ? false : client_.quickConnectEnabled();

        pool_.post([this, reached, reachedName, resumed, quick] {
            signInBusy_ = false;
            statusLine_.clear();
            signInServerName_ = reachedName.empty() ? editProfile_.title()
                                                    : reachedName;

            // What answered is what gets remembered, and it joins the
            // profile's addresses rather than replacing them.
            editProfile_.url = reached;
            if (editProfile_.name.empty()) editProfile_.name = reachedName;
            if (editProfile_.id.empty())   editProfile_.id   = client_.serverId();
            bool held = false;
            for (const std::string& url : editProfile_.endpoints) {
                if (SameAddress(url, reached)) { held = true; break; }
            }
            if (!held) editProfile_.endpoints.push_back(reached);
            if (resumed) editProfile_.userName = client_.userName();
            JellyfinClient::rememberServer(editProfile_);
            savedServers_ = JellyfinClient::savedServers();

            if (resumed) {
                LOGF("[auth] session for %s reused", reached.c_str());
                closeSheet();
                toast("Signed in as " + client_.userName());
                loadLibraries();
                return;
            }

            signInQuickConnect_ = quick;
            if (quick) beginQuickConnect();
        });
    });
}

void App::openEditSheet(int savedIndex)
{
    if (savedIndex < 0 || savedIndex >= (int)savedServers_.size()) return;
    editIndex_     = savedIndex;
    editProfile_   = savedServers_[(size_t)savedIndex];
    editEndpoint_  = -1;
    sheet_         = ServerSheet::Edit;
    sheetRow_      = 0;
    sheetScrollPx_ = 0.0f;
    errorLine_.clear();
}

void App::closeSheet()
{
    if (sheet_ == ServerSheet::SignIn) client_.quickConnectCancel();
    sheet_         = ServerSheet::None;
    sheetRow_      = 0;
    sheetScrollPx_ = 0.0f;
    quickConnectCode_.clear();
    signInPassword_.clear();
    statusLine_.clear();
    errorLine_.clear();
}

void App::keepEditedProfile()
{
    JellyfinClient::rememberServer(editProfile_);
    savedServers_ = JellyfinClient::savedServers();
}

void App::beginQuickConnect()
{
    signInBusy_ = true;
    statusLine_ = "Asking for a code";
    quickConnectCode_.clear();

    pool_.submit([this] {
        std::string error, code;
        if (!client_.quickConnectStart(code, error)) {
            pool_.post([this, error] {
                // The password fields are on the same panel, so this is
                // a line of text rather than a dead end.
                signInBusy_         = false;
                signInQuickConnect_ = false;
                statusLine_.clear();
                LOGF("[auth] quick connect unavailable: %s", error.c_str());
            });
            return;
        }

        pool_.post([this, code] {
            signInBusy_       = false;
            quickConnectCode_ = code;
            statusLine_       = "Waiting for approval";
            nextPollMs_       = Platform::NowMs() + kPollIntervalMs;
            signInDeadlineMs_ = Platform::NowMs() + kSignInWindowMs;
        });
    });
}

void App::submitCredentials()
{
    if (signInBusy_) return;
    if (signInUser_.empty()) {
        errorLine_ = "Enter a user name first";
        return;
    }

    signInBusy_ = true;
    errorLine_.clear();
    statusLine_ = "Signing in";

    const std::string user = signInUser_;
    const std::string pass = signInPassword_;
    pool_.submit([this, user, pass] {
        std::string error;
        const bool ok = client_.authenticateByName(user, pass, error);
        pool_.post([this, ok, error] {
            signInBusy_ = false;
            statusLine_.clear();
            if (!ok) {
                errorLine_ = error;
                return;
            }
            // Not kept a moment longer than it takes to send.
            signInPassword_.clear();
            editProfile_.userName = client_.userName();
            keepEditedProfile();
            closeSheet();
            toast("Signed in as " + client_.userName());
            loadLibraries();
        });
    });
}

void App::pollQuickConnect()
{
    if (pollInFlight_) return;
    pollInFlight_ = true;

    pool_.submit([this] {
        std::string error;
        const QuickConnectState state = client_.quickConnectPoll(error);

        if (state == QuickConnectState::Approved) {
            std::string finishError;
            const bool ok = client_.quickConnectFinish(finishError);
            pool_.post([this, ok, finishError] {
                pollInFlight_ = false;
                if (!ok) {
                    quickConnectCode_.clear();
                    statusLine_.clear();
                    errorLine_ = finishError;
                    return;
                }
                editProfile_.userName = client_.userName();
                keepEditedProfile();
                closeSheet();
                toast("Signed in as " + client_.userName());
                loadLibraries();
            });
            return;
        }

        pool_.post([this, state] {
            pollInFlight_ = false;
            if (state == QuickConnectState::Expired) {
                quickConnectCode_.clear();
                statusLine_.clear();
                errorLine_ = "That code expired";
            }
        });
    });
}

std::string App::manualUrl() const
{
    const std::string host = Trimmed(manualHost_);
    if (host.empty()) return "";
    const std::string base = (manualSecure_ ? "https://" : "http://") + host;
    return manualPort_.empty() ? base : base + ":" + manualPort_;
}

void App::seedManualFrom(const std::string& url)
{
    manualHost_.clear();
    manualPort_.clear();
    manualSecure_ = BJ_HAS_TLS;

    std::string typed = Trimmed(url);
    const size_t scheme = typed.find("://");
    if (scheme != std::string::npos) {
        manualSecure_ = (typed.compare(0, scheme, "https") == 0);
        typed.erase(0, scheme + 3);
    }
    const size_t slash = typed.find('/');
    if (slash != std::string::npos) typed.erase(slash);
    // Only a run of digits after the colon is a port. Anything else belongs
    // to the host and taking it apart would be wrong.
    const size_t colon = typed.rfind(':');
    if (colon != std::string::npos && colon + 1 < typed.size()) {
        const std::string tail = typed.substr(colon + 1);
        bool digits = true;
        for (char c : tail) if (c < '0' || c > '9') digits = false;
        if (digits) {
            manualPort_ = tail;
            typed.erase(colon);
        }
    }
    manualHost_ = typed;
}

void App::openManualSheet(AddressFor purpose, const std::string& seed,
                          ServerSheet back)
{
    seedManualFrom(seed);
    manualFor_     = purpose;
    manualReturn_  = back;
    sheet_         = ServerSheet::Manual;
    sheetRow_      = 1;
    sheetScrollPx_ = 0.0f;
    errorLine_.clear();
}

void App::commitManualSheet()
{
    const std::string url = manualUrl();
    if (url.empty()) {
        errorLine_ = "An address first.";
        return;
    }

    switch (manualFor_) {
        case AddressFor::NewServer: {
            JfSavedServer profile;
            profile.url = url;
            profile.endpoints.push_back(url);
            connectTo(profile);
            return;
        }
        case AddressFor::Endpoint:
            if (editEndpoint_ >= 0 &&
                editEndpoint_ < (int)editProfile_.endpoints.size()) {
                editProfile_.endpoints[(size_t)editEndpoint_] = url;
            } else {
                editProfile_.endpoints.push_back(url);
            }
            keepEditedProfile();
            break;
        case AddressFor::ProfileSeerr:
            editProfile_.seerrUrl   = url;
            editProfile_.seerrSetup = 1;
            keepEditedProfile();
            break;
        case AddressFor::RequestServer:
            seerrFormAddress_ = url;
            // From Settings this only fills the form in. Elsewhere it is
            // the whole setup, and commitRequestServer reads searchTerm_.
            if (!settings_.requestServerByHand()) {
                searchTerm_ = url;
                sheet_ = manualReturn_;
                commitRequestServer();
                return;
            }
            break;
    }
    sheet_    = manualReturn_;
    sheetRow_ = 0;
    sheetScrollPx_ = 0.0f;
}

// ---------------------------------------------------------------- sheets

std::vector<App::SheetRow> App::sheetRows() const
{
    std::vector<SheetRow> rows;
    auto add = [&rows](SheetRow::Kind kind, const std::string& label,
                       const std::string& value, int index) {
        SheetRow row;
        row.kind  = kind;
        row.label = label;
        row.value = value;
        row.index = index;
        rows.push_back(row);
    };
    auto heading = [&add](const char* title) {
        add(SheetRow::Kind::Heading, title, "", 0);
    };
    auto note = [&add](const std::string& text) {
        add(SheetRow::Kind::Note, "", text, 0);
    };

    if (sheet_ == ServerSheet::Manual) {
        heading("ADD A SERVER");
        add(SheetRow::Kind::ManualScheme, "Protocol",
            manualSecure_ ? "https" : "http", 0);
        add(SheetRow::Kind::ManualHost, "Address",
            manualHost_.empty() ? "name or IP address" : manualHost_, 0);
        add(SheetRow::Kind::ManualPort, "Port",
            manualPort_.empty() ? "none" : manualPort_, 0);
        note(manualHost_.empty()
                 ? "Leave the port out for a server behind a proxy, which "
                   "answers on the protocol's own. Jellyfin on its own is "
                   "usually 8096."
                 : manualUrl());
        add(SheetRow::Kind::ManualGo, "", "Connect", 0);
        return rows;
    }

    if (sheet_ == ServerSheet::SignIn) {
        if (signInBusy_ && quickConnectCode_.empty()) {
            note(statusLine_.empty() ? "Working" : statusLine_);
        }
        if (!quickConnectCode_.empty()) {
            add(SheetRow::Kind::SignInCode, "", quickConnectCode_, 0);
        } else if (!signInQuickConnect_ && !signInBusy_) {
            note("Quick Connect is off on this server, so a name and "
                 "password is the way in.");
        } else if (!signInBusy_) {
            add(SheetRow::Kind::SignInRetryCode, "Quick Connect",
                "get a code to approve", 0);
        }

        heading("OR TYPE YOUR DETAILS");
        add(SheetRow::Kind::SignInUser, "User name",
            signInUser_.empty() ? "not set" : signInUser_, 0);
        add(SheetRow::Kind::SignInPassword, "Password",
            signInPassword_.empty() ? "not set"
                                    : std::string(signInPassword_.size(), '*'), 0);
        add(SheetRow::Kind::SignInGo, "",
            signInBusy_ ? "Signing in" : "Sign in", 0);
        return rows;
    }

    if (sheet_ == ServerSheet::Edit) {
        add(SheetRow::Kind::EditName, "Name",
            editProfile_.label.empty()
                ? (editProfile_.name.empty()
                       ? std::string("not set")
                       : editProfile_.name + ", its own name")
                : editProfile_.label, 0);
        add(SheetRow::Kind::EditFace, "Icon", "", 0);
        add(SheetRow::Kind::EditTint, "Color", "", 0);

        heading("ADDRESSES");
        note("Every way this same server can be reached. They are tried in "
             "order, so the one at home belongs above the one from outside.");
        for (size_t i = 0; i < editProfile_.endpoints.size(); ++i) {
            add(SheetRow::Kind::EditEndpoint, "", editProfile_.endpoints[i],
                (int)i);
        }
        add(SheetRow::Kind::EditAddEndpoint, "", "Add another address", 0);

        heading("REQUESTS");
        add(SheetRow::Kind::EditSeerrMode, "Seerr",
            editProfile_.seerrSetup == 0 ? "found beside this server"
                                         : "at an address of its own", 0);
        if (editProfile_.seerrSetup != 0) {
            add(SheetRow::Kind::EditSeerrAddress, "Address",
                editProfile_.seerrUrl.empty() ? "not set" : editProfile_.seerrUrl,
                0);
        }

        heading("");
        if (!editProfile_.userName.empty()) {
            add(SheetRow::Kind::EditSignOut, "",
                "Sign out of " + editProfile_.userName, 0);
        }
        add(SheetRow::Kind::EditForget, "", "Forget this server", 0);
        add(SheetRow::Kind::EditDone, "", "Done", 0);
        return rows;
    }

    return rows;
}

int App::nextSheetRow(const std::vector<SheetRow>& rows, int from, int step) const
{
    for (int at = from + step; at >= 0 && at < (int)rows.size(); at += step) {
        const SheetRow::Kind kind = rows[(size_t)at].kind;
        if (kind == SheetRow::Kind::Heading)    continue;
        if (kind == SheetRow::Kind::Note)       continue;
        if (kind == SheetRow::Kind::SignInCode) continue;
        return at;
    }
    return from;
}

void App::drawSheet()
{
    if (sheet_ == ServerSheet::None) return;

    render_.fillRect({ 0, 0, logicalW_, logicalH_ }, Palette::Shadow);

    const int panelW = (logicalW_ - 80 > 760) ? 760 : logicalW_ - 80;
    // Clear of the hint bar: the buttons it names still work while a panel
    // is up, so it cannot be covered by one.
    const int panelH = logicalH_ - 96 - kHintBarHeight;
    const SDL_Rect panel = { logicalW_ / 2 - panelW / 2, 48, panelW, panelH };
    render_.fillRoundedRect(panel, 14, Palette::Panel);
    render_.strokeRect(panel, Palette::PanelHi, 2);

    const int left  = panel.x + 32;
    const int width = panel.w - 64;
    const int cx    = panel.x + panel.w / 2;
    int y = panel.y + 28;

    std::string title, subtitle;
    switch (sheet_) {
        case ServerSheet::SignIn:
            title    = "Sign in";
            subtitle = signInServerName_.empty()
                     ? HostOf(client_.serverUrl())
                     : signInServerName_ + "  -  " + HostOf(client_.serverUrl());
            break;
        case ServerSheet::Edit:
            title    = editProfile_.title();
            subtitle = HostOf(editProfile_.url);
            break;
        default:
            break;
    }
    render_.drawTextClipped(title, left, y, width, FontSize::Title,
                            Palette::Text);
    y += 44;
    if (!subtitle.empty()) {
        render_.drawTextClipped(subtitle, left, y, width, FontSize::Small,
                                Palette::TextDim);
        y += 30;
    }

    // A way out that does not need a controller button or a system gesture.
    const SDL_Rect close = { panel.x + panel.w - 60, panel.y + 16, 44, 44 };
    noteZone(close, Action::Back);
    drawCross(close, isPressed(close) ? Palette::Danger : Palette::TextDim);

    const int bottom = panel.y + panel.h - 20;
    const std::vector<SheetRow> rows = sheetRows();
    const int count = (int)rows.size();

    // Rows come and go under the focus while a panel is up: a code arrives,
    // an address is added. Never leave it on something that cannot be
    // pressed.
    if (sheetRow_ >= count) sheetRow_ = count - 1;
    if (sheetRow_ < 0) sheetRow_ = 0;
    if (count > 0) {
        const SheetRow::Kind here = rows[(size_t)sheetRow_].kind;
        if (here == SheetRow::Kind::Heading || here == SheetRow::Kind::Note ||
            here == SheetRow::Kind::SignInCode) {
            sheetRow_ = nextSheetRow(rows, sheetRow_, 1);
        }
    }

    const SDL_Rect clip = { panel.x + 8, y, panel.w - 16, bottom - y };
    sheetViewHeight_ = clip.h;
    if (sheetScrollPx_ > sheetMaxScrollPx_) sheetScrollPx_ = sheetMaxScrollPx_;
    if (sheetScrollPx_ < 0.0f) sheetScrollPx_ = 0.0f;

    const int origin = y - (int)(sheetScrollPx_ + 0.5f);
    y = origin;
    sheetRowTop_.assign((size_t)count, 0);
    sheetRowHeight_.assign((size_t)count, 0);

    render_.pushClip(clip);
    clipZones(&clip);

    for (int i = 0; i < count; ++i) {
        const SheetRow& row = rows[(size_t)i];
        const bool focused = (i == sheetRow_);
        sheetRowTop_[(size_t)i] = y - origin;

        if (row.kind == SheetRow::Kind::Heading) {
            const int height = row.label.empty() ? 24 : 44;
            sheetRowHeight_[(size_t)i] = height;
            if (!row.label.empty() && y + height >= clip.y && y <= bottom) {
                render_.drawText(row.label, left, y + 12, FontSize::Small,
                                 Palette::Accent);
            }
            y += height;
            continue;
        }

        if (row.kind == SheetRow::Kind::Note) {
            const int used = render_.drawTextWrapped(row.value, left, y + 4,
                                                     width, FontSize::Small,
                                                     Palette::TextDim, 4);
            sheetRowHeight_[(size_t)i] = used + 16;
            y += used + 16;
            continue;
        }

        if (row.kind == SheetRow::Kind::SignInCode) {
            const int height = 232;
            sheetRowHeight_[(size_t)i] = height;

            const int codeW = (width > 520) ? 520 : width;
            const SDL_Rect box = { cx - codeW / 2, y + 8, codeW, 120 };
            render_.fillRoundedRect(box, 16, Palette::PanelHi);
            render_.strokeRect(box, Palette::Accent, 3);

            // Letter spaced: read off a television across a room.
            std::string spaced;
            for (size_t at = 0; at < row.value.size(); ++at) {
                if (at) spaced += ' ';
                spaced += row.value[at];
            }
            render_.drawTextClipped(spaced, cx, box.y + 18, codeW - 24,
                                    FontSize::Display, Palette::Text,
                                    Align::Center);

            std::string waiting = statusLine_;
            const uint64_t now = Platform::NowMs();
            if (signInDeadlineMs_ > now) {
                char buf[64];
                const int left_s = (int)((signInDeadlineMs_ - now) / 1000);
                std::snprintf(buf, sizeof(buf), "  -  expires in %d:%02d",
                              left_s / 60, left_s % 60);
                waiting += buf;
            }
            render_.drawTextClipped(waiting, cx, box.y + box.h + 14, width,
                                    FontSize::Small, Palette::TextDim,
                                    Align::Center);
            render_.drawTextWrapped(
                "In Jellyfin on any device, open your user menu, choose "
                "Quick Connect and enter this code.",
                left, box.y + box.h + 42, width, FontSize::Small,
                Palette::TextDim, 2);
            y += height;
            continue;
        }

        if (row.kind == SheetRow::Kind::EditFace ||
            row.kind == SheetRow::Kind::EditTint) {
            const int height = 104;
            sheetRowHeight_[(size_t)i] = height;
            if (y + height < clip.y || y > bottom) { y += height; continue; }

            render_.drawText(row.label, left, y + 8, FontSize::Body,
                             focused ? Palette::Text : Palette::TextDim);

            const bool faces = (row.kind == SheetRow::Kind::EditFace);
            const int swatches = faces ? Icon::kServerFaceCount
                                       : Palette::kServerTintCount;
            const int side = 52;
            const int gap  = (width - swatches * side) / (swatches > 1 ? swatches - 1 : 1);
            for (int at = 0; at < swatches; ++at) {
                const SDL_Rect box = { left + at * (side + gap), y + 40,
                                       side, side };
                noteZone(box, HitZone::Kind::SheetRow, i * 100 + at);
                const bool chosen = faces ? (editProfile_.face == at)
                                          : (editProfile_.tint == at);
                if (faces) {
                    render_.fillRoundedRect(box, 10, Palette::PanelHi);
                    render_.drawUiIcon(Icon::kServerFaces[at].glyph,
                                       { box.x + 10, box.y + 10, side - 20,
                                         side - 20 },
                                       chosen ? Palette::Text : Palette::TextDim);
                } else {
                    const Palette::ServerTint& tint = Palette::kServerTints[at];
                    render_.fillRoundedRect(box, 10, tint.from);
                    render_.fillGradient({ box.x, box.y + 10, box.w,
                                           box.h - 20 }, tint.to, false, 0, 210);
                }
                if (chosen) render_.strokeRect(box, Palette::Accent, 3);
            }
            y += height;
            continue;
        }

        const int height = 78;
        sheetRowHeight_[(size_t)i] = height;
        if (y + height < clip.y || y > bottom) { y += height; continue; }

        const SDL_Rect box = { left, y, width, height - 8 };
        noteZone(box, HitZone::Kind::SheetRow, i * 100);

        // The buttons read as buttons, the rest as rows.
        const bool isButton = (row.kind == SheetRow::Kind::ManualGo ||
                               row.kind == SheetRow::Kind::SignInGo ||
                               row.kind == SheetRow::Kind::EditDone ||
                               row.kind == SheetRow::Kind::EditForget ||
                               row.kind == SheetRow::Kind::EditSignOut);
        if (isButton) {
            const bool danger = (row.kind == SheetRow::Kind::EditForget);
            drawButton(box, row.value,
                       row.kind == SheetRow::Kind::ManualGo ||
                       row.kind == SheetRow::Kind::SignInGo ||
                       row.kind == SheetRow::Kind::EditDone, focused);
            if (danger) {
                render_.strokeRect(box, focused ? Palette::Danger
                                                : Palette::PanelHi, 2);
            }
            y += height;
            continue;
        }

        render_.fillRoundedRect(box, 8, focused ? Palette::PanelHi
                                                : Palette::Background);
        if (focused) render_.strokeRect(box, Palette::Accent, 3);

        if (!row.label.empty()) {
            render_.drawText(row.label, box.x + 20, box.y + 14, FontSize::Body,
                             focused ? Palette::Text : Palette::TextDim);
            render_.drawTextClipped(row.value, box.x + box.w - 20, box.y + 16,
                                    box.w / 2, FontSize::Small,
                                    Palette::TextDim, Align::Right);
        } else {
            render_.drawTextClipped(row.value, box.x + 20, box.y + 20,
                                    box.w - 40, FontSize::Body,
                                    focused ? Palette::Text : Palette::TextDim);
        }
        y += height;
    }

    clipZones(nullptr);
    render_.popClip();

    const int content = y - origin;
    sheetMaxScrollPx_ = (float)(content > clip.h ? content - clip.h : 0);
    if (sheetScrollPx_ > sheetMaxScrollPx_) sheetScrollPx_ = sheetMaxScrollPx_;

    if (!errorLine_.empty()) {
        render_.drawTextClipped(errorLine_, cx, bottom - 6, width,
                                FontSize::Small, Palette::Danger, Align::Center);
    }
}

void App::handleSheetAction(Action action)
{
    const std::vector<SheetRow> rows = sheetRows();
    if (rows.empty()) { closeSheet(); return; }
    if (sheetRow_ >= (int)rows.size()) sheetRow_ = (int)rows.size() - 1;
    if (sheetRow_ < 0) sheetRow_ = 0;

    const SheetRow::Kind here = rows[(size_t)sheetRow_].kind;
    if (here == SheetRow::Kind::Heading || here == SheetRow::Kind::Note ||
        here == SheetRow::Kind::SignInCode) {
        sheetRow_ = nextSheetRow(rows, sheetRow_, 1);
    }

    switch (action) {
        case Action::Back:
            // Edited details are kept on the way out: there is a Done row,
            // but backing out of a form and losing the typing is the kind of
            // thing that makes people set a server up twice.
            if (sheet_ == ServerSheet::Edit) keepEditedProfile();
            closeSheet();
            return;
        case Action::Up:
            sheetRow_ = nextSheetRow(rows, sheetRow_, -1);
            break;
        case Action::Down:
            sheetRow_ = nextSheetRow(rows, sheetRow_, 1);
            break;
        case Action::Left:
        case Action::Right: {
            // The pickers are a row of swatches, so sideways walks them.
            const SheetRow& row = rows[(size_t)sheetRow_];
            const int step = (action == Action::Right) ? 1 : -1;
            if (row.kind == SheetRow::Kind::ManualScheme) {
#if BJ_HAS_TLS
                manualSecure_ = !manualSecure_;
#endif
            } else if (row.kind == SheetRow::Kind::EditFace) {
                editProfile_.face =
                    (editProfile_.face + step + Icon::kServerFaceCount) %
                    Icon::kServerFaceCount;
            } else if (row.kind == SheetRow::Kind::EditTint) {
                editProfile_.tint =
                    (editProfile_.tint + step + Palette::kServerTintCount) %
                    Palette::kServerTintCount;
            }
            return;
        }
        case Action::Options: {
            // An address the profile no longer needs.
            const SheetRow& row = rows[(size_t)sheetRow_];
            if (row.kind == SheetRow::Kind::EditEndpoint &&
                editProfile_.endpoints.size() > 1) {
                editProfile_.endpoints.erase(
                    editProfile_.endpoints.begin() + row.index);
                keepEditedProfile();
            }
            return;
        }
        case Action::Accept:
            activateSheetRow(rows[(size_t)sheetRow_]);
            return;
        default:
            return;
    }

    // Whatever the focus landed on has to be on screen.
    if (sheetRow_ >= 0 && (size_t)sheetRow_ < sheetRowTop_.size() &&
        sheetViewHeight_ > 0) {
        const float top    = (float)sheetRowTop_[(size_t)sheetRow_];
        const float bottom = top + (float)sheetRowHeight_[(size_t)sheetRow_];
        if (top < sheetScrollPx_) sheetScrollPx_ = top;
        if (bottom > sheetScrollPx_ + (float)sheetViewHeight_) {
            sheetScrollPx_ = bottom - (float)sheetViewHeight_;
        }
        if (sheetScrollPx_ > sheetMaxScrollPx_) sheetScrollPx_ = sheetMaxScrollPx_;
        if (sheetScrollPx_ < 0.0f) sheetScrollPx_ = 0.0f;
    }
}

void App::activateSheetRow(const SheetRow& row)
{
    switch (row.kind) {
        case SheetRow::Kind::ManualScheme:
#if BJ_HAS_TLS
            manualSecure_ = !manualSecure_;
#endif
            return;
        case SheetRow::Kind::ManualHost:
            beginTextEntry(KeyboardFor::ManualHost, manualHost_);
            return;
        case SheetRow::Kind::ManualPort:
            beginTextEntry(KeyboardFor::ManualPort, manualPort_);
            return;
        case SheetRow::Kind::ManualGo:
            commitManualSheet();
            return;

        case SheetRow::Kind::SignInRetryCode:
            errorLine_.clear();
            beginQuickConnect();
            return;
        case SheetRow::Kind::SignInUser:
            beginTextEntry(KeyboardFor::SignInUser, signInUser_);
            return;
        case SheetRow::Kind::SignInPassword:
            beginTextEntry(KeyboardFor::SignInPassword);
            return;
        case SheetRow::Kind::SignInGo:
            submitCredentials();
            return;

        case SheetRow::Kind::EditName:
            beginTextEntry(KeyboardFor::ServerLabel, editProfile_.label);
            return;
        case SheetRow::Kind::EditFace:
            editProfile_.face = (editProfile_.face + 1) % Icon::kServerFaceCount;
            return;
        case SheetRow::Kind::EditTint:
            editProfile_.tint =
                (editProfile_.tint + 1) % Palette::kServerTintCount;
            return;
        case SheetRow::Kind::EditEndpoint:
            editEndpoint_ = row.index;
            openManualSheet(AddressFor::Endpoint, row.value, ServerSheet::Edit);
            return;
        case SheetRow::Kind::EditAddEndpoint:
            editEndpoint_ = -1;
            openManualSheet(AddressFor::Endpoint, "", ServerSheet::Edit);
            return;
        case SheetRow::Kind::EditSeerrMode:
            // A Seerr with its own login is set up in Settings, which is
            // where the password lives.
            editProfile_.seerrSetup = (editProfile_.seerrSetup == 0) ? 1 : 0;
            return;
        case SheetRow::Kind::EditSeerrAddress:
            openManualSheet(AddressFor::ProfileSeerr, editProfile_.seerrUrl,
                            ServerSheet::Edit);
            return;

        case SheetRow::Kind::EditSignOut: {
            const bool current = SameAddress(client_.serverUrl(),
                                             editProfile_.url);
            editProfile_.userName.clear();
            keepEditedProfile();
            if (current) {
                pool_.submit([this] { client_.signOut(); });
            }
            toast("Signed out");
            return;
        }
        case SheetRow::Kind::EditForget: {
            const int at = editIndex_;
            closeSheet();
            forgetSavedServer(at);
            return;
        }
        case SheetRow::Kind::EditDone:
            keepEditedProfile();
            closeSheet();
            return;

        default:
            return;
    }
}

void App::rebuildSidebar()
{
    sidebar_.clear();

    // Seerr has no libraries, so its sidebar is its own lists.
    if (activeSource_ == MediaSource::Seerr) {
        for (int i = 0; i < kDiscoverModeCount; ++i) {
            sidebar_.push_back({ SidebarEntry::Kind::Discover,
                                 kDiscoverModes[i].title, "", i });
        }
        for (int i = 0; i < kRequestFilterCount; ++i) {
            sidebar_.push_back({ SidebarEntry::Kind::Requests,
                                 kRequestFilters[i].title, "", i });
        }
        sidebar_.push_back({ SidebarEntry::Kind::Search, "Search", "", 0 });
        return;
    }

    sidebar_.push_back({ SidebarEntry::Kind::Home,   "Home",   "", 0 });
    sidebar_.push_back({ SidebarEntry::Kind::Search, "Search", "", 0 });

    std::string musicId;
    int musicCount = 0;
    for (const JfLibrary& library : libraries_) {
        sidebar_.push_back({ SidebarEntry::Kind::Library, library.name,
                             library.id, 0 });
        if (library.collectionType != "music") continue;
        ++musicCount;
        musicId = library.id;
    }

    musicLibraryId_ = (musicCount == 1) ? musicId : std::string();
    haveMusic_      = musicCount > 0;
}

namespace {
struct ServiceTab { MediaSource source; const char* label; Color color; };
const ServiceTab kServiceTabs[] = {
    { MediaSource::Jellyfin, "Jellyfin", { 0x8B, 0x5C, 0xF6 } },
    { MediaSource::Seerr,    "Seerr",    { 0x4C, 0x9A, 0xFF } },
};
constexpr int kServiceTabCount = 2;

// The bar is two rows: which server, then which service.
constexpr int kServerRowHeight = 46;
constexpr int kTabRowHeight    = 64;
constexpr int kBottomBarHeight = kServerRowHeight + kTabRowHeight;
constexpr int kGearWidth       = 56;
}  // namespace

void App::switchSource(MediaSource source)
{
    if (source == activeSource_) return;
    if (source == MediaSource::Jellyfin && !client_.signedIn()) {
        bottomBarFocused_ = false;
        showServers();
        return;
    }
    if (source == MediaSource::Seerr && !seerr_.configured()) {
        if (!settings_.requestServerByHand() && !seerrAutoTried_ &&
            client_.signedIn()) {
            toast("Looking for Seerr");
            tryRequestServerBesideJellyfin();
        } else {
            toast("No Seerr server: set one up in Settings");
        }
        return;
    }

    activeSource_ = source;
    showingSeerr_ = (source == MediaSource::Seerr);
    // Focus moves into the service rather than staying on the bar.
    bottomBarFocused_ = false;
    sidebarFocused_   = true;
    items_.clear();
    homeRows_.clear();
    navStack_.clear();
    drill_ = false;
    itemIndex_ = 0;
    rebuildSidebar();
    libraryIndex_ = 0;
    if (showingSeerr_) {
        discoverMode_ = 0;
        loadDiscover();                  // sets Browse itself
    } else {
        screen_ = Screen::Home;
        loadHome();
    }
}

// What a library holds, for the queries that want telling. Filters2 returns
// the genres of everything under a parent unless it is told which types are
// being browsed, so a film library would otherwise offer genres that only
// exist on albums.
std::string App::browseItemTypes(const std::string& libraryId) const
{
    for (const JfLibrary& library : libraries_) {
        if (library.id != libraryId) continue;
        if (library.collectionType == "music")     return "MusicAlbum";
        if (library.collectionType == "tvshows")   return "Series";
        if (library.collectionType == "movies")    return "Movie";
        break;
    }
    // A mixed or unlabeled library, where naming a type would hide things.
    return std::string();
}

bool App::isMusicLibrary(const std::string& libraryId) const
{
    for (const JfLibrary& library : libraries_) {
        if (library.id == libraryId) return library.collectionType == "music";
    }
    return false;
}

void App::openSidebarEntry(int index)
{
    if (textEntryOpen()) cancelTextEntry();

    if (index < 0 || index >= (int)sidebar_.size()) return;

    drill_ = false;
    musicOpen_ = (sidebar_[(size_t)index].kind == SidebarEntry::Kind::Library &&
                  isMusicLibrary(sidebar_[(size_t)index].libraryId));
    libraryIndex_ = index;

    switch (sidebar_[index].kind) {
        case SidebarEntry::Kind::Home:
            screen_       = Screen::Home;
            showingSeerr_ = false;
            homeRows_.clear();
            loadHome();
            break;
        case SidebarEntry::Kind::Discover:
            showingSeerr_ = true;
            discoverMode_ = sidebar_[index].mode;
            loadDiscover();              // sets Browse: a list is a grid
            break;
        case SidebarEntry::Kind::Requests:
            showingSeerr_ = true;
            loadRequests(sidebar_[index].mode);
            break;
        case SidebarEntry::Kind::Search:
            // Text entry starts on A, so passing over Search does not
            // capture the keyboard.
            screen_ = Screen::Browse;
            if (searchTerm_.empty()) {
                items_.clear();
                curTitle_ = "Search";
                navStack_.clear();
            }
            break;
        case SidebarEntry::Kind::Library:
            screen_ = Screen::Browse;
            if (musicOpen_) {
                musicSection_ = 0;
                loadMusicSection(0, sidebar_[index].libraryId);
            } else {
                loadLibraryItems(index);
            }
            break;
        case SidebarEntry::Kind::Music:
            screen_ = Screen::Browse;
            loadMusicSection(sidebar_[index].mode, sidebar_[index].libraryId);
            break;
        case SidebarEntry::Kind::Settings:
            showSettings(Screen::Home);
            settingsRow_ = 1;   // 0 is the JELLYFIN heading
            break;
        case SidebarEntry::Kind::Services:
            // Landing on the row selects nothing: left and right pick a tab,
            // accept switches. See handleServiceTabs.
            break;
    }
}

// Seerr's lists, drawn by the same grid as everything else.
void App::resetPaging()
{
    pageLoader_ = nullptr;
    pageNext_   = 0;
    pageTotal_  = 0;
    pageLoading_ = false;
}

void App::appendPage(int requestId, const std::vector<JfItem>& fetched,
                     int nextPage, int total)
{
    if (requestId != itemsRequestId_) return;

    // Trending shifts between requests, so a title can arrive twice.
    for (const JfItem& item : fetched) {
        bool seen = false;
        for (const JfItem& have : items_) {
            if (have.id == item.id) { seen = true; break; }
        }
        if (!seen) items_.push_back(item);
    }

    pageNext_    = nextPage;
    pageTotal_   = total;
    pageLoading_ = false;
}

void App::maybeLoadMore()
{
    if (!pageLoader_ || pageNext_ <= 0 || pageLoading_) return;
    if (items_.empty()) return;

    // Whichever is further down: what is on screen, or what has the
    // focus. Scrolling does not move the focus, so it cannot be alone.
    const GridMetrics grid = gridMetrics();
    int reach = itemIndex_;

    if (curKind_ == LevelKind::Tracks) {
        const int listBody = logicalH_ - kTopBarHeight - 24 - kHintBarHeight - 12;
        const int header   = drilledIn() ? trackHeaderHeight() : 0;
        const int lastRow  = (int)((gridScrollPx_ - header + listBody) /
                                   kTrackRowHeight);
        if (lastRow + 1 > reach) reach = lastRow + 1;
    } else {
        const int rowStride = grid.tileHeight + grid.gapY;
        if (rowStride <= 0) return;
        const int gridBody = logicalH_ - grid.originY - kHintBarHeight - 8;
        const int lastRow  = (int)((gridScrollPx_ + gridBody) / rowStride);
        const int seen     = (lastRow + 1) * grid.columns;
        if (seen > reach) reach = seen;
    }

    // Two rows of headroom, so the fetch lands before the end does.
    const int trigger = (int)items_.size() - grid.columns * 2;
    if (reach < trigger) return;

    pageLoading_ = true;
    pageLoader_(pageNext_, itemsRequestId_);
}

int App::resetGrid(LevelKind kind, const std::string& title)
{
    curKind_   = kind;
    curTitle_  = title;
    items_.clear();
    itemIndex_ = 0;
    gridScrollPx_ = gridScrollTargetPx_ = 0.0f;
    itemsLoading_ = true;
    errorLine_.clear();
    // The level above kept its own; this one pages only if it says how.
    resetPaging();
    return ++itemsRequestId_;
}

int App::beginGridLoad(const std::string& title)
{
    const int requestId = resetGrid(LevelKind::Library, title);
    curParentId_.clear();
    navStack_.clear();
    drill_ = false;
    screen_ = Screen::Browse;
    resetPaging();
    return requestId;
}

void App::firstPage(int requestId, const std::vector<JfItem>& found,
                    const std::string& error, int nextPage, int total)
{
    if (requestId != itemsRequestId_) return;
    items_ = found;
    itemIndex_ = 0;
    gridScrollPx_ = gridScrollTargetPx_ = 0.0f;
    itemsLoading_ = false;
    pageNext_  = nextPage;
    pageTotal_ = total;
    errorLine_ = found.empty() ? error : std::string();
}

void App::loadRequests(int filter)
{
    if (filter < 0 || filter >= kRequestFilterCount) filter = 0;

    const int requestId = beginGridLoad(kRequestFilters[filter].title);
    const std::string which = kRequestFilters[filter].filter;

    pageLoader_ = [this, which](int page, int requestId) {
        pool_.submit([this, which, requestId, page] {
            std::string error;
            SeerrClient::Page info;
            std::vector<JfItem> found =
                seerr_.requests(which.c_str(), page, BJ_REQUEST_LIST, error, info);
            const int next = info.more() ? info.page + 1 : 0;
            const int total = info.totalResults;
            pool_.post([this, requestId, found, next, total] {
                appendPage(requestId, found, next, total);
            });
        });
    };

    pool_.submit([this, which, requestId] {
        std::string error;
        SeerrClient::Page info;
        std::vector<JfItem> found =
            seerr_.requests(which.c_str(), 1, BJ_REQUEST_LIST, error, info);
        const int next = info.more() ? 2 : 0;
        const int total = info.totalResults;
        pool_.post([this, found, error, requestId, next, total] {
            firstPage(requestId, found, error, next, total);
        });
    });
}

void App::loadDiscover()
{
    if (discoverMode_ < 0 || discoverMode_ >= kDiscoverModeCount) discoverMode_ = 0;
    const DiscoverMode& mode = kDiscoverModes[discoverMode_];

    // Film and show genres have different ids.
    const std::string media = mode.media;
    if (discoverGenresFor_ != media) {
        discoverGenre_.clear();
        discoverGenreName_.clear();
        discoverGenresFor_ = media;
        discoverGenres_.clear();
    }

    std::string path = mode.path;
    if (!discoverGenre_.empty() && mode.media[0]) {
        path += (path.find('?') == std::string::npos ? "?" : "&");
        path += "genre=" + discoverGenre_;
    }

    const int requestId = beginGridLoad(
        discoverGenreName_.empty() ? std::string(mode.title)
                                   : mode.title + (": " + discoverGenreName_));

    pageLoader_ = [this, path](int page, int requestId) {
        pool_.submit([this, path, requestId, page] {
            std::string error;
            SeerrClient::Page info;
            std::vector<JfItem> chunk =
                seerr_.discover(path.c_str(), page, error, info);

            std::vector<JfItem> found;
            for (const JfItem& item : chunk) {
                if (!item.artUrl.empty()) found.push_back(item);
            }
            const int next = info.more() ? info.page + 1 : 0;
            pool_.post([this, requestId, found, next] {
                appendPage(requestId, found, next, 0);
            });
        });
    };

    pool_.submit([this, path, requestId] {
        std::string error;
        SeerrClient::Page info;
        std::vector<JfItem> chunk = seerr_.discover(path.c_str(), 1, error, info);

        std::vector<JfItem> found;
        for (const JfItem& item : chunk) {
            if (!item.artUrl.empty()) found.push_back(item);
        }
        LOGV("[seerr] %s: %lu of %d", path.c_str(),
             (unsigned long)found.size(), info.totalResults);
        const int next = info.more() ? 2 : 0;
        // Filtered client side, so the server's total is not reachable.
        const int total = 0;
        pool_.post([this, found, error, requestId, next, total] {
            firstPage(requestId, found, error, next, total);
        });
    });

    // Fetched once per media type.
    if (!media.empty() && discoverGenres_.empty()) {
        pool_.submit([this, media] {
            std::string error;
            std::vector<JfItem> found = seerr_.genres(media.c_str(), error);
            pool_.post([this, media, found] {
                if (discoverGenresFor_ != media) return;
                discoverGenres_ = found;
            });
        });
    }
}

// What the interface lays itself out to.
void App::rememberWindowSize()
{
    if (!window_) return;
    // Only the restored size, not a maximized or fullscreen one.
    if (SDL_GetWindowFlags(window_) &
        (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) {
        return;
    }
    int w = 0, h = 0;
    SDL_GetWindowSize(window_, &w, &h);
    if (w < 640 || h < 480) return;

    // Where it was left, as well as how big, so reopening puts it back.
    int x = 0, y = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    const bool moved = (x != settings_.windowX || y != settings_.windowY);
    settings_.windowX = x;
    settings_.windowY = y;

    if (!moved && w == settings_.windowWidth && h == settings_.windowHeight) return;
    settings_.windowWidth  = w;
    settings_.windowHeight = h;
    settings_.save();
}

void App::updateLayoutSize()
{
#if BJ_HANDHELD
    // Native density puts a 22 pixel face at a couple of millimetres, so
    // lay out smaller and let the frame scale up.
    {
        int outW = 0, outH = 0;
        SDL_GetRendererOutputSize(sdl_, &outW, &outH);
        if (outW > 0 && outH > 0) {
            // A fraction of a density-independent pixel, not a fixed
            // count across: that ties text to pixels rather than size.
            float ddpi = 0.0f, hdpi = 0.0f, vdpi = 0.0f;
            float density = 2.0f;
            if (SDL_GetDisplayDPI(0, &ddpi, &hdpi, &vdpi) == 0 && hdpi > 1.0f) {
                density = hdpi / 160.0f;
            }
            // A device that reports something absurd should still be usable.
            if (density < 1.0f) density = 1.0f;
            if (density > 5.0f) density = 5.0f;

            // Puts 22 unit body text near 15dp.
            const float kUnitsPerDp = 1.47f;
            const int shortSide = (outW < outH) ? outW : outH;
            int units = (int)((shortSide / density) * kUnitsPerDp + 0.5f);
            if (units < 440)  units = 440;
            if (units > 1300) units = 1300;

            // A scale, not a logical size. Both put the same number of
            // units across, but a logical size also installs a letterbox
            // viewport, and after a rotation SDL sizes that from the width
            // the window used to have: everything then draws into a band the
            // old width and the screen's new height.
            //
            // The aspect is preserved by construction here, so there is
            // nothing for a letterbox to correct anyway.
            const int shortOut = (outW < outH) ? outW : outH;
            const float scale  = (float)shortOut / (float)units;
            if (scale > 0.0f) {
                SDL_RenderSetLogicalSize(sdl_, 0, 0);
                // The viewport survives a rotation at the width the window
                // used to have, and everything after it is clipped to that
                // band. Nothing else puts it back.
                SDL_RenderSetViewport(sdl_, nullptr);
                SDL_RenderSetClipRect(sdl_, nullptr);
                SDL_RenderSetScale(sdl_, scale, scale);
                androidUnitsW_ = (int)((float)outW / scale + 0.5f);
                androidUnitsH_ = (int)((float)outH / scale + 0.5f);
            }
        }
    }
#elif !defined(__WIIU__) && !defined(_XBOX)
    // Points, not pixels: a bigger window shows more of the library
    // rather than the same amount larger. The scale below cuts text and
    // artwork at what the display really is.
    {
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window_, &winW, &winH);
        if (winW > 0 && winH > 0) SDL_RenderSetLogicalSize(sdl_, winW, winH);
    }
#endif

#if BJ_HANDHELD
    logicalW_ = androidUnitsW_;
    logicalH_ = androidUnitsH_;
#else
    // Zero without a logical size, which is the case off the Wii U.
    SDL_RenderGetLogicalSize(sdl_, &logicalW_, &logicalH_);
#endif
    if (logicalW_ <= 0 || logicalH_ <= 0) {
        SDL_GetRendererOutputSize(sdl_, &logicalW_, &logicalH_);
    }
    if (logicalW_ <= 0 || logicalH_ <= 0) {
        logicalW_ = 1280;
        logicalH_ = 720;
    }

    // Text and artwork are cut at the real pixel size, so a scaled up
    // layout is still a sharp one.
    int outW = 0, outH = 0;
    SDL_GetRendererOutputSize(sdl_, &outW, &outH);
    if (outH > 0 && logicalH_ > 0) {
        const float scale = (float)outH / (float)logicalH_;
        render_.setPixelScale(scale);
        if (art_) art_->setPixelScale(scale);
    }

    sidebarWidth_ = logicalW_ / 4;
    if (sidebarWidth_ > kSidebarWidthMax) sidebarWidth_ = kSidebarWidthMax;
    if (sidebarWidth_ < kSidebarWidthMin) sidebarWidth_ = kSidebarWidthMin;

#if BJ_HANDHELD
    // Upright there is no room for both, so the sidebar becomes a drawer.
    sidebarDocked_ = logicalW_ >= logicalH_;
    if (!sidebarDocked_) {
        sidebarWidth_ = (logicalW_ * 3) / 4;
        if (sidebarWidth_ > kSidebarDrawerMax) sidebarWidth_ = kSidebarDrawerMax;
    }
#endif
    if (sidebarDocked_) {
        drawerOpen_ = false;
        drawerPx_   = 0.0f;
        sidebarX_   = 0;
    }
    contentLeft_ = sidebarDocked_ ? sidebarWidth_ : 0;
}

// Fetched together, so the home screen arrives complete.
void App::loadHome()
{
    if (homeLoading_) return;
    homeLoading_ = true;
    homeRows_.clear();
    homeRow_ = 0;

    // Read here rather than in the worker: the sidebar is this thread's.
    std::vector<std::pair<std::string, std::string> > shelves;
    for (const SidebarEntry& entry : sidebar_) {
        if (entry.kind != SidebarEntry::Kind::Library) continue;
        if (entry.libraryId.empty()) continue;
        shelves.push_back(std::make_pair(entry.libraryId, entry.title));
        if ((int)shelves.size() >= kHomeShelfMax) break;
    }

    pool_.submit([this, shelves] {
        std::string error;
        std::vector<HomeRow> rows;

        std::vector<JfItem> resume = client_.resumable(error);
        if (!resume.empty()) rows.push_back({ "Continue Watching", resume, 0 });

        std::vector<JfItem> next = client_.nextUp(error);
        if (!next.empty()) rows.push_back({ "Next up", next, 0 });

        for (size_t i = 0; i < shelves.size(); ++i) {
            std::vector<JfItem> newest =
                client_.recentlyAdded(error, kHomeShelfItems, shelves[i].first);
            if (!newest.empty()) {
                rows.push_back({ "Latest " + shelves[i].second, newest, 0 });
            }
        }
        if (shelves.empty()) {
            std::vector<JfItem> latest = client_.recentlyAdded(error);
            if (!latest.empty()) rows.push_back({ "Recently added", latest, 0 });
        }

        std::vector<JfItem> loved = client_.favorites(error);
        if (!loved.empty()) rows.push_back({ "Favorites", loved, 0 });

        LOGF("[home] %lu row(s)", (unsigned long)rows.size());

        pool_.post([this, rows] {
            homeRows_ = rows;
            homeRow_  = 0;
            homeLoading_ = false;
        });
    });
}

void App::loadLibraries()
{
    screen_     = Screen::Browse;
    statusLine_ = "Loading libraries";
    errorLine_.clear();
    libraryError_.clear();

    // Seerr is paired to the library, so a different one brings its own.
    if (seerrPairedWith_ != client_.serverUrl()) {
        seerrPairedWith_ = client_.serverUrl();
        seerr_.pairWith(seerrPairedWith_);
        seerrAutoTried_ = false;
    }

    pool_.submit([this] {
        std::string error;
        std::vector<JfLibrary> libs;

        // macOS fails the request that raises its local network prompt,
        // and fails it at once. A request that took its time failing met a
        // server that is off or away, and asking again only makes somebody
        // wait four times as long to be told so.
        bool slowFailure = false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            error.clear();
            const uint64_t started = Platform::NowMs();
            libs = client_.libraries(error);
            if (!libs.empty() || error.empty()) break;
            LOGF("[library] attempt %d: %s", attempt + 1, error.c_str());
            if (Platform::NowMs() - started > 3000) { slowFailure = true; break; }
            bj::SleepMs(1500);
        }
        LOGF("[library] %lu librarie(s)%s%s", (unsigned long)libs.size(),
             error.empty() ? "" : " - ", error.c_str());

        // Asked here rather than on the way back: the answer is a request,
        // and the main thread is drawing.
        const bool signedOut = libs.empty() && !slowFailure &&
                               !client_.sessionValid();

        pool_.post([this, libs, error, signedOut] {
            libraries_    = libs;
            // Only a failed request: a server that answers with nothing is
            // a different problem, and says so below.
            libraryError_ = (libs.empty() && !signedOut) ? error : std::string();
            if (!libraryError_.empty()) {
                // It may only have moved. If discovery finds it elsewhere,
                // this carries on there without anybody pressing anything.
                pendingReconnect_ = client_.serverUrl();
                startDiscovery();
            }
            rebuildSidebar();
            libraryIndex_ = 0;
            if (libs.empty()) {
                // An expired session answers with no libraries, which is
                // indistinguishable from an empty one. Ask for the sign in
                // rather than showing a library that looks broken.
                if (signedOut) {
                    JfSavedServer profile;
                    for (const JfSavedServer& saved : savedServers_) {
                        if (ProfileHas(saved, client_.serverUrl())) {
                            profile = saved;
                            break;
                        }
                    }
                    if (profile.url.empty()) profile.url = client_.serverUrl();
                    client_.releaseSession();
                    showServers();
                    toast("The server asked for a sign in again");
                    connectTo(profile);
                    return;
                }
                errorLine_  = error.empty() ? "This account has no libraries" : error;
                statusLine_ = "Nothing to show";
                return;
            }
            statusLine_.clear();
            tryRequestServerBesideJellyfin();
            openSidebarEntry(0);
        });
    });
}

namespace {

const char* kBrowseMenuTitles[] = { "Sort", "Order", "Show", "Genre" };

// What each entry under Show asks the server for.
struct ShowOption { const char* label; const char* filters; int isFavorite; };
const ShowOption kShowOptions[] = {
    { "Everything",       "",             -1 },
    { "Not watched",      "IsUnplayed",   -1 },
    { "Watched",          "IsPlayed",     -1 },
    { "Favorites",        "",              1 },
    { "Started",          "IsResumable",  -1 },
};

}  // namespace

std::string App::browseCacheKey(const std::string& libraryId) const
{
    int sortCount = 0;
    const JfSortOption* sorts = JfSortOptions(sortCount);
    const int sortIndex = (browseSort_ >= 0 && browseSort_ < sortCount) ? browseSort_ : 0;

    return libraryId + "|" + sorts[sortIndex].sortBy +
           (browseDescending_ ? "|desc" : "|asc") + "|" +
           bj::ToString(browseShow_) + "|" + browseGenre_;
}

void App::applyBrowseFilters(JfQuery& query) const
{
    int sortCount = 0;
    const JfSortOption* sorts = JfSortOptions(sortCount);
    const int sortIndex = (browseSort_ >= 0 && browseSort_ < sortCount) ? browseSort_ : 0;
    query.sortBy    = sorts[sortIndex].sortBy;
    query.sortOrder = browseDescending_ ? "Descending" : "Ascending";

    const int showCount = (int)(sizeof(kShowOptions) / sizeof(kShowOptions[0]));
    if (browseShow_ > 0 && browseShow_ < showCount) {
        query.filters    = kShowOptions[browseShow_].filters;
        query.isFavorite = kShowOptions[browseShow_].isFavorite;
    }
    if (!browseGenre_.empty()) {
        query.genres    = browseGenre_;
        query.recursive = true;
    }
    if (!query.filters.empty() || query.isFavorite >= 0) query.recursive = true;
}

void App::loadBrowseFilterOptions(const std::string& libraryId)
{
    if (libraryId.empty() || browseFiltersFor_ == libraryId) return;
    browseFiltersFor_ = libraryId;
    browseFilters_ = JfFilterOptions();

    // Read here rather than in the worker: the library list is this
    // thread's.
    const std::string types = browseItemTypes(libraryId);

    pool_.submit([this, libraryId, types] {
        JfFilterOptions options;
        std::string error;
        if (!client_.filterOptions(libraryId, types, options, error)) return;
        pool_.post([this, options, libraryId] {
            if (browseFiltersFor_ != libraryId) return;
            browseFilters_ = options;
        });
    });
}

int App::browseMenuOptionCount(int tab) const
{
    // The lists are in the sidebar; only a genre is chosen here.
    if (activeSource_ == MediaSource::Seerr) {
        (void)tab;
        return (int)discoverGenres_.size() + 1;
    }
    switch (tab) {
        case 0: { int count = 0; JfSortOptions(count); return count; }
        case 1: return 2;
        case 2: return (int)(sizeof(kShowOptions) / sizeof(kShowOptions[0]));
        case 3: return (int)browseFilters_.genres.size() + 1;
        default: return 0;
    }
}

void App::applyBrowseMenuChoice(int tab, int row)
{
    if (activeSource_ == MediaSource::Seerr) {
        (void)tab;
        if (row == 0) {
            discoverGenre_.clear();
            discoverGenreName_.clear();
        } else {
            const int which = row - 1;
            if (which < 0 || which >= (int)discoverGenres_.size()) return;
            // The id is a discover path: the fragment after "genre=".
            std::string path;
            ParseSeerrPathId(discoverGenres_[(size_t)which].id, path);
            const size_t equals = path.rfind("genre=");
            discoverGenre_ = (equals == std::string::npos)
                           ? std::string() : path.substr(equals + 6);
            discoverGenreName_ = discoverGenres_[(size_t)which].name;
        }
        loadDiscover();
        return;
    }

    int sortCount = 0;
    const JfSortOption* sorts = JfSortOptions(sortCount);

    switch (tab) {
        case 0:
            if (row < 0 || row >= sortCount) return;
            browseSort_ = row;
            browseDescending_ = sorts[row].descendingByDefault;
            break;
        case 1:
            browseDescending_ = (row == 1);
            break;
        case 2:
            browseShow_ = row;
            break;
        case 3:
            browseGenre_ = (row == 0) ? std::string()
                                      : browseFilters_.genres[(size_t)(row - 1)];
            break;
        default:
            return;
    }
    loadLibraryItems(libraryIndex_);
}

void App::handleBrowseMenuAction(Action action)
{
    const int tabs = (activeSource_ == MediaSource::Seerr) ? 1 : 4;
    const int count = browseMenuOptionCount(browseMenuTab_);

    switch (action) {
        case Action::Back:
        case Action::Options:
            browseMenuOpen_ = false;
            break;
        case Action::Left:
            if (browseMenuTab_ > 0) { --browseMenuTab_; browseMenuRow_ = 0; }
            break;
        case Action::Right:
            if (browseMenuTab_ + 1 < tabs) { ++browseMenuTab_; browseMenuRow_ = 0; }
            break;
        case Action::Up:
            if (browseMenuRow_ > 0) --browseMenuRow_;
            break;
        case Action::Down:
            if (browseMenuRow_ + 1 < count) ++browseMenuRow_;
            break;
        case Action::Accept:
            applyBrowseMenuChoice(browseMenuTab_, browseMenuRow_);
            browseMenuOpen_ = false;
            break;
        default:
            break;
    }
}

void App::drawBrowseMenu()
{
    const bool discovering = (activeSource_ == MediaSource::Seerr);
    const char* const kDiscoverTitles[] = { "Genre" };
    const int tabCount = discovering ? 1 : 4;

    const int panelW = 400;
    const int panelX = logicalW_ - panelW - 40;
    const int panelY = kTopBarHeight + 20;
    const int panelH = logicalH_ - panelY - 90;
    render_.fillRoundedRect({ panelX, panelY, panelW, panelH }, 12, Palette::Panel);

    int x = panelX + 20;
    for (int i = 0; i < tabCount; ++i) {
        const bool active = (i == browseMenuTab_);
        const std::string title = discovering ? kDiscoverTitles[i]
                                              : kBrowseMenuTitles[i];
        const int width = render_.textWidth(title, FontSize::Body) + 22;
        if (active) {
            render_.fillRoundedRect({ x - 10, panelY + 14, width, 34 }, 8,
                                    Palette::Accent);
        }
        render_.drawText(title, x, panelY + 20, FontSize::Body,
                         active ? Palette::Text : Palette::TextDim);
        x += width + 6;
    }

    const int rowHeight = 38;
    const int listTop = panelY + 66;
    const int visible = (panelH - 76) / rowHeight;
    const int count = browseMenuOptionCount(browseMenuTab_);
    int first = 0;
    if (browseMenuRow_ >= visible) first = browseMenuRow_ - visible + 1;

    int sortCount = 0;
    const JfSortOption* sorts = JfSortOptions(sortCount);

    for (int i = first; i < count && i - first < visible; ++i) {
        const int y = listTop + (i - first) * rowHeight;
        const bool focused = (i == browseMenuRow_);
        noteZone({ panelX + 10, y - 4, panelW - 20, rowHeight - 4 },
                 HitZone::Kind::MenuRow, i);
        if (focused) {
            render_.fillRoundedRect({ panelX + 10, y - 4, panelW - 20, rowHeight - 4 },
                                    8, Palette::PanelHi);
        }

        std::string label;
        bool current = false;
        if (discovering) {
            if (i == 0) {
                label   = "Any genre";
                current = discoverGenreName_.empty();
            } else {
                label   = discoverGenres_[(size_t)(i - 1)].name;
                current = (label == discoverGenreName_);
            }
            render_.drawTextClipped(label, panelX + 24, y, panelW - 70,
                                    FontSize::Body,
                                    focused ? Palette::Text : Palette::TextDim);
            if (current) {
                render_.fillRoundedRect({ panelX + panelW - 34, y + 8, 10, 10 }, 5,
                                        Palette::Accent);
            }
            continue;
        }
        switch (browseMenuTab_) {
            case 0:
                label   = sorts[i].label;
                current = (i == browseSort_);
                break;
            case 1:
                label   = (i == 0) ? "Ascending" : "Descending";
                current = (browseDescending_ == (i == 1));
                break;
            case 2:
                label   = kShowOptions[i].label;
                current = (i == browseShow_);
                break;
            default:
                if (i == 0) {
                    label   = "Any genre";
                    current = browseGenre_.empty();
                } else {
                    label   = browseFilters_.genres[(size_t)(i - 1)];
                    current = (label == browseGenre_);
                }
                break;
        }

        render_.drawTextClipped(label, panelX + 24, y, panelW - 70, FontSize::Body,
                                focused ? Palette::Text : Palette::TextDim);
        if (current) {
            render_.fillRoundedRect({ panelX + panelW - 34, y + 8, 10, 10 }, 5,
                                    Palette::Accent);
        }
    }
}

void App::loadLibraryItems(int sidebarIndex)
{
    if (sidebarIndex < 0 || sidebarIndex >= (int)sidebar_.size()) return;
    if (sidebar_[sidebarIndex].kind != SidebarEntry::Kind::Library) return;

    libraryIndex_ = sidebarIndex;
    items_.clear();
    itemIndex_    = 0;
    gridScrollPx_ = 0.0f;
    gridScrollTargetPx_ = 0.0f;
    itemsLoading_ = true;

    // Switching libraries starts a fresh navigation path.
    navStack_.clear();
    drill_ = false;
    curKind_     = LevelKind::Library;
    curTitle_    = sidebar_[sidebarIndex].title;
    curParentId_ = sidebar_[sidebarIndex].libraryId;
    curSeriesId_.clear();

    JfLibrary library;
    library.id   = sidebar_[sidebarIndex].libraryId;
    library.name = sidebar_[sidebarIndex].title;
    for (const JfLibrary& candidate : libraries_) {
        if (candidate.id == library.id) { library = candidate; break; }
    }
    const int requestId = ++itemsRequestId_;
    loadBrowseFilterOptions(library.id);
    const std::string cacheKey = browseCacheKey(library.id);

    // Built here: the menu can change while a fetch is in flight.
    JfQuery query;
    query.parentId         = library.id;
    query.includeItemTypes = DefaultItemTypesFor(library.collectionType);
    query.limit            = kLibraryPageSize;
    applyBrowseFilters(query);

    // Before the cache is consulted: a cached listing still pages.
    resetPaging();
    pageLoader_ = [this, query](int page, int requestId) {
        JfQuery next = query;
        next.startIndex = (page - 1) * kLibraryPageSize;
        pool_.submit([this, next, requestId, page] {
            std::string error;
            int total = 0;
            std::vector<JfItem> fetched = client_.items(next, error, total);
            const int following =
                (next.startIndex + (int)fetched.size() < total && !fetched.empty())
                    ? page + 1 : 0;
            pool_.post([this, requestId, fetched, following, total] {
                appendPage(requestId, fetched, following, total);
            });
        });
    };

    std::map<std::string, CachedListing>::const_iterator hit =
        itemsCache_.find(cacheKey);
    if (hit != itemsCache_.end()) {
        items_        = hit->second.items;
        itemsLoading_ = false;
        errorLine_.clear();
        pageNext_     = hit->second.nextPage;
        pageTotal_    = hit->second.total;
        return;
    }

    pool_.submit([this, library, requestId, cacheKey, query] {
        std::string error;
        int total = 0;
        std::vector<JfItem> fetched = client_.items(query, error, total);

        LOGV("[library] %s: %lu item(s)%s%s", library.name.c_str(),
             (unsigned long)fetched.size(),
             error.empty() ? "" : " - ", error.c_str());
        const int next = ((int)fetched.size() < total && !fetched.empty()) ? 2 : 0;
        pool_.post([this, fetched, error, requestId, cacheKey, next, total] {
            // The user moved on before this landed; drop it.
            if (requestId != itemsRequestId_) return;

            items_        = fetched;
            itemIndex_    = 0;
            gridScrollPx_ = 0.0f;
            gridScrollTargetPx_ = 0.0f;
            itemsLoading_ = false;
            pageNext_     = next;
            pageTotal_    = total;
            if (fetched.empty() && !error.empty()) {
                errorLine_ = error;
            } else {
                errorLine_.clear();
                if (!fetched.empty()) {
                    CachedListing entry;
                    entry.items    = fetched;
                    entry.nextPage = next;
                    entry.total    = total;
                    itemsCache_[cacheKey] = entry;
                }
            }
        });
    });
}

void App::pushCurrentLevel()
{
    BrowseLevel level;
    level.kind           = curKind_;
    level.title          = curTitle_;
    level.parentId       = curParentId_;
    level.seriesId       = curSeriesId_;
    level.items          = items_;
    level.itemIndex      = itemIndex_;
    level.scrollPx       = gridScrollPx_;
    level.scrollTargetPx = gridScrollTargetPx_;
    level.pageLoader     = pageLoader_;
    level.pageNext       = pageNext_;
    level.pageTotal      = pageTotal_;
    navStack_.push_back(std::move(level));
}

bool App::popLevel()
{
    if (navStack_.empty()) return false;

    BrowseLevel level = std::move(navStack_.back());
    navStack_.pop_back();

    curKind_     = level.kind;
    curTitle_    = level.title;
    curParentId_ = level.parentId;
    curSeriesId_ = level.seriesId;
    items_       = std::move(level.items);
    itemIndex_   = level.itemIndex;
    // Restore the scroll exactly, so coming back does not re-animate.
    gridScrollPx_       = level.scrollPx;
    gridScrollTargetPx_ = level.scrollTargetPx;
    itemsLoading_ = false;
    errorLine_.clear();
    pageLoader_  = std::move(level.pageLoader);
    pageNext_    = level.pageNext;
    pageTotal_   = level.pageTotal;
    // Whatever was being fetched was for the level just left.
    pageLoading_ = false;
    // Nothing in flight for this level matters any more.
    ++itemsRequestId_;
    return true;
}

std::string App::breadcrumb() const
{
    std::string path;
    for (const BrowseLevel& level : navStack_) {
        if (level.kind == LevelKind::Library) continue;   // the sidebar shows it
        path += level.title + "   >   ";
    }
    if (curKind_ != LevelKind::Library) path += curTitle_;
    return path;
}

// Decides what pressing A on a tile means: drill in, or open the detail page.
void App::enterItem(int itemIndex)
{
    if (itemIndex < 0 || itemIndex >= (int)items_.size()) return;
    const JfItem item = items_[itemIndex];

    // A Seerr result has no seasons, and its id means nothing to Jellyfin.
    if (item.source == MediaSource::Seerr && item.type != "Genre") {
        openDetail(itemIndex);
        return;
    }

    if (openMusicItem(item, items_, itemIndex)) return;

    if (item.type == "Series") {
        pushCurrentLevel();
        loadSeasons(item.id, item.name);
        return;
    }
    if (item.type == "Season") {
        pushCurrentLevel();
        // Episodes come from the series endpoint, so carry the series id down.
        loadEpisodes(curSeriesId_.empty() ? curParentId_ : curSeriesId_,
                     item.id, item.name);
        return;
    }
    // A genre or another list Seerr builds.
    std::string discoverPath;
    if (ParseSeerrPathId(item.id, discoverPath)) {
        pushCurrentLevel();
        curKind_     = LevelKind::Folder;
        curTitle_    = item.name;
        curParentId_ = item.id;
        items_.clear();
        itemIndex_ = 0;
        gridScrollPx_ = gridScrollTargetPx_ = 0.0f;
        itemsLoading_ = true;
        const int requestId = ++itemsRequestId_;
        pool_.submit([this, discoverPath, requestId] {
            std::string error;
            std::vector<JfItem> found = seerr_.discover(discoverPath.c_str(), 1, error);
            pool_.post([this, found, error, requestId] {
                if (requestId != itemsRequestId_) return;
                items_ = found;
                itemIndex_ = 0;
                gridScrollPx_ = gridScrollTargetPx_ = 0.0f;
                itemsLoading_ = false;
                errorLine_ = found.empty() ? error : std::string();
            });
        });
        return;
    }

    // A collection or an album: whatever is inside it, in its own order.
    if (item.isFolder && item.source == MediaSource::Jellyfin) {
        pushCurrentLevel();
        loadFolder(item.id, item.name);
        return;
    }
    openDetail(itemIndex);
}

void App::loadFolder(const std::string& folderId, const std::string& title)
{
    // One level further in, not a fresh start: Back comes out of it.
    const int requestId = resetGrid(LevelKind::Folder, title);
    curParentId_ = folderId;
    screen_      = Screen::Browse;

    JfQuery q;
    q.parentId = folderId;
    q.sortBy   = "SortName";
    q.limit    = kLibraryPageSize;

    pageLoader_ = [this, q](int page, int requestId) {
        JfQuery next = q;
        next.startIndex = (page - 1) * kLibraryPageSize;
        pool_.submit([this, next, requestId, page] {
            std::string error;
            int total = 0;
            std::vector<JfItem> fetched = client_.items(next, error, total);
            const int following =
                (next.startIndex + (int)fetched.size() < total && !fetched.empty())
                    ? page + 1 : 0;
            pool_.post([this, requestId, fetched, following, total] {
                appendPage(requestId, fetched, following, total);
            });
        });
    };

    pool_.submit([this, q, requestId] {
        std::string error;
        int total = 0;
        std::vector<JfItem> fetched = client_.items(q, error, total);
        const int next = ((int)fetched.size() < total && !fetched.empty()) ? 2 : 0;
        pool_.post([this, fetched, error, requestId, next, total] {
            firstPage(requestId, fetched, error, next, total);
        });
    });
}

// A different endpoint per section, not one listing with a filter.
void App::loadMusicSection(int section, const std::string& libraryId)
{
    const char* title = (section >= 0 && section < kMusicSectionCount)
                      ? kMusicSections[section] : "Music";
    const int requestId = beginGridLoad(title);
    curParentId_ = libraryId;
    curSeriesId_.clear();

    switch (section) {
        case 1: curKind_ = LevelKind::Artists;   break;
        case 2: curKind_ = LevelKind::Genres;    break;
        case 3: curKind_ = LevelKind::Playlists; break;
        case 4: curKind_ = LevelKind::Tracks;    break;
        default: curKind_ = LevelKind::Albums;   break;
    }
    const LevelKind kind = curKind_;

    // One fetch for every page: where it starts is the only difference.
    // Playlists come whole, so they never say there is more.
    auto fetch = [this, kind, libraryId](int startIndex, std::string& error,
                                         int& total) {
        std::vector<JfItem> fetched;
        if (kind == LevelKind::Artists) {
            fetched = client_.albumArtists(libraryId, error, startIndex,
                                           kLibraryPageSize, &total);
        } else if (kind == LevelKind::Playlists) {
            if (startIndex == 0) fetched = client_.playlists(error);
            total = (int)fetched.size();
        } else {
            JfQuery q;
            q.parentId   = libraryId;
            q.recursive  = true;
            q.limit      = kLibraryPageSize;
            q.startIndex = startIndex;
            if (kind == LevelKind::Genres) {
                q.includeItemTypes = "MusicGenre";
                q.recursive = false;
            } else if (kind == LevelKind::Tracks) {
                q.includeItemTypes = "Audio";
                q.extraFields = "AlbumArtist,Album,AlbumId";
            } else {
                q.includeItemTypes = "MusicAlbum";
                q.extraFields = "AlbumArtist";
            }
            fetched = client_.items(q, error, total);
        }
        return fetched;
    };

    pageLoader_ = [this, fetch](int page, int requestId) {
        pool_.submit([this, fetch, page, requestId] {
            const int start = (page - 1) * kLibraryPageSize;
            std::string error;
            int total = 0;
            std::vector<JfItem> fetched = fetch(start, error, total);
            const int following =
                (start + (int)fetched.size() < total && !fetched.empty())
                    ? page + 1 : 0;
            pool_.post([this, requestId, fetched, following, total] {
                appendPage(requestId, fetched, following, total);
            });
        });
    };

    pool_.submit([this, fetch, requestId] {
        std::string error;
        int total = 0;
        std::vector<JfItem> fetched = fetch(0, error, total);
        const int next = ((int)fetched.size() < total && !fetched.empty()) ? 2 : 0;
        pool_.post([this, fetched, error, requestId, next, total] {
            firstPage(requestId, fetched, error, next, total);
        });
    });
}

void App::loadAlbumTracks(const JfItem& album)
{
    const std::string albumId = album.id;
    const int requestId = resetGrid(LevelKind::Tracks, album.name);
    curParentId_ = albumId;
    curAlbum_    = album;

    // The grid query carries a name and a cover and nothing else.
    pool_.submit([this, albumId] {
        JfItem full;
        std::string error;
        if (!client_.itemDetailsFull(albumId, full, error)) return;
        pool_.post([this, full, albumId] {
            if (curParentId_ == albumId) curAlbum_ = full;
        });
    });

    pool_.submit([this, albumId, requestId] {
        std::string error;
        std::vector<JfItem> fetched = client_.albumTracks(albumId, error);
        if (fetched.empty() && error.empty()) error = "No tracks here";
        pool_.post([this, fetched, error, requestId] {
            firstPage(requestId, fetched, error, 0, (int)fetched.size());
        });
    });
}

void App::loadPlaylistTracks(const JfItem& playlist)
{
    const int requestId = resetGrid(LevelKind::Tracks, playlist.name);
    curParentId_ = playlist.id;
    curAlbum_    = playlist;

    const std::string playlistId = playlist.id;
    pool_.submit([this, playlistId, requestId] {
        std::string error;
        std::vector<JfItem> fetched = client_.playlistItems(playlistId, error);
        if (fetched.empty() && error.empty()) error = "Nothing on this playlist";
        pool_.post([this, fetched, error, requestId] {
            firstPage(requestId, fetched, error, 0, (int)fetched.size());
        });
    });
}

void App::loadArtistAlbums(const JfItem& artist)
{
    const int requestId = resetGrid(LevelKind::Albums, artist.name);
    curParentId_.clear();

    const std::string artistId = artist.id;
    pool_.submit([this, artistId, requestId] {
        std::string error;
        int total = 0;
        JfQuery q;
        q.includeItemTypes = "MusicAlbum";
        q.recursive  = true;
        q.albumArtistIds = artistId;
        q.sortBy     = "ProductionYear,SortName";
        q.limit      = kLibraryPageSize;
        q.extraFields = "AlbumArtist";
        std::vector<JfItem> fetched = client_.items(q, error, total);
        if (fetched.empty() && error.empty()) error = "Nothing by this artist";
        pool_.post([this, fetched, error, requestId, total] {
            firstPage(requestId, fetched, error, 0, total);
        });
    });
}

void App::loadGenreAlbums(const JfItem& genre)
{
    const int requestId = resetGrid(LevelKind::Albums, genre.name);
    curParentId_.clear();

    const std::string name = genre.name;
    pool_.submit([this, name, requestId] {
        std::string error;
        int total = 0;
        JfQuery q;
        q.includeItemTypes = "MusicAlbum";
        q.recursive  = true;
        q.genres     = name;
        q.limit      = kLibraryPageSize;
        q.extraFields = "AlbumArtist";
        std::vector<JfItem> fetched = client_.items(q, error, total);
        if (fetched.empty() && error.empty()) error = "Nothing in this genre";
        pool_.post([this, fetched, error, requestId, total] {
            firstPage(requestId, fetched, error, 0, total);
        });
    });
}

void App::loadSeasons(const std::string& seriesId, const std::string& title)
{
    const int requestId = resetGrid(LevelKind::Seasons, title);
    curParentId_ = seriesId;
    curSeriesId_ = seriesId;

    pool_.submit([this, seriesId, title, requestId] {
        std::string error;
        std::vector<JfItem> fetched = client_.seasons(seriesId, error);
        if (fetched.empty() && error.empty()) error = "No seasons here";

        // One season is a folder with one thing in it. Its episodes are
        // what anybody opening the show wants, so they come straight up,
        // and Back goes to the shows since the folder was never shown.
        if (fetched.size() == 1) {
            const std::string seasonId = fetched[0].id;
            std::string episodesError;
            std::vector<JfItem> episodes =
                client_.episodes(seriesId, seasonId, episodesError);
            if (!episodes.empty()) {
                pool_.post([this, episodes, seriesId, seasonId, title, requestId] {
                    if (requestId != itemsRequestId_) return;
                    const int episodesId = resetGrid(LevelKind::Episodes, title);
                    curParentId_ = seasonId;
                    curSeriesId_ = seriesId;
                    firstPage(episodesId, episodes, std::string(), 0, 0);
                });
                return;
            }
        }
        pool_.post([this, fetched, error, requestId] {
            firstPage(requestId, fetched, error, 0, 0);
        });
    });
}

void App::loadEpisodes(const std::string& seriesId, const std::string& seasonId,
                       const std::string& title)
{
    const int requestId = resetGrid(LevelKind::Episodes, title);
    curParentId_ = seasonId;
    curSeriesId_ = seriesId;

    pool_.submit([this, seriesId, seasonId, requestId] {
        std::string error;
        std::vector<JfItem> fetched = client_.episodes(seriesId, seasonId, error);
        if (fetched.empty() && error.empty()) error = "No episodes here";
        pool_.post([this, fetched, error, requestId] {
            firstPage(requestId, fetched, error, 0, 0);
        });
    });
}

// Music opens into itself rather than onto a detail page. False for
// anything that is not music, which is left to the caller.
bool App::openMusicItem(const JfItem& item, const std::vector<JfItem>& list,
                        int index)
{
    if (item.source != MediaSource::Jellyfin) return false;

    if (IsTrack(item)) {
        playQueue(list, index);
        return true;
    }

    const bool album  = (item.type == "MusicAlbum");
    const bool artist = (item.type == "MusicArtist" || item.type == "AlbumArtist");
    const bool genre  = (item.type == "MusicGenre");
    const bool list_  = (item.type == "Playlist");
    if (!album && !artist && !genre && !list_) return false;

    // Inside a library it is one more level. From Home, Search or a page
    // it is a trip that Back brings home again.
    if (screen_ == Screen::Browse && (drill_ || !onSearchScreen())) pushCurrentLevel();
    else                                                           beginDrill();

    if (album)       loadAlbumTracks(item);
    else if (artist) loadArtistAlbums(item);
    else if (genre)  loadGenreAlbums(item);
    else             loadPlaylistTracks(item);
    return true;
}

void App::leaveDetail()
{
    if (!detailStack_.empty()) {
        const JfItem back = detailStack_.back();
        detailStack_.pop_back();
        const std::vector<JfItem> keep = detailStack_;
        openDetailItem(back);
        detailStack_ = keep;
        return;
    }
    screen_ = lastList_;
}

void App::openDetail(int itemIndex)
{
    if (itemIndex < 0 || itemIndex >= (int)items_.size()) return;
    detailStack_.clear();
    openDetailItem(items_[(size_t)itemIndex]);
}


// Only for a title the library does not have: owning it answers the
// question already.
void App::loadDetailWatch(const JfItem& item)
{
#if BJ_HAS_SERVICES
    detailWatch_ = WatchAvailability();
    detailWatchFor_.clear();

    if (item.source != MediaSource::Seerr) return;
    configureWatch();
    if (!watch_.configured()) return;

    std::string tmdbId = item.tmdbId;
    if (tmdbId.empty()) {
        // A Seerr id carries the TMDB one inside it.
        std::string kind;
        long long parsed = 0;
        if (ParseSeerrItemId(item.id, kind, parsed)) {
            tmdbId = bj::ToString(parsed);
        }
    }
    if (tmdbId.empty()) return;

    const std::string kind = (item.type == "Series") ? "tv" : "movie";
    detailWatchFor_ = tmdbId;

    pool_.submit([this, kind, tmdbId] {
        WatchAvailability found;
        std::string error;
        if (!watch_.availability(kind, tmdbId, found, error)) {
            LOGF("[watch] %s %s: %s", kind.c_str(), tmdbId.c_str(),
                 error.c_str());
            return;
        }
        pool_.post([this, found, tmdbId] {
            if (detailWatchFor_ != tmdbId) return;
            detailWatch_ = found;
        });
    });
#else
    (void)item;
#endif
}

void App::openDetailItem(const JfItem& item)
{
    // The search field was still collecting keys behind this page, which
    // ate the first press of Back.
    if (textEntryOpen()) cancelTextEntry();
    detailItem_ = item;
    detailSimilarFocus_ = -1;
    detailActionFocus_  = 0;
    screen_     = Screen::Detail;
    detailSimilar_.clear();
    detailScrollPx_ = 0.0f;
    loadDetailWatch(item);

    // The grid query omits Overview, so fetch the full record now.
    const std::string itemId = detailItem_.id;

    // A single title carries genres, runtime and cast; a listing does not.
    std::string mediaType;
    long long tmdbId = 0;
    if (detailItem_.source == MediaSource::Seerr &&
        ParseSeerrItemId(itemId, mediaType, tmdbId)) {
        // Whichever can answer: a request server proxies TMDB, a key
        // asks it directly.
        configureWatch();
        const bool viaSeerr = seerr_.configured();
        pool_.submit([this, itemId, mediaType, tmdbId, viaSeerr] {
            JfItem full;
            std::string error;
            const bool ok =
                viaSeerr ? seerr_.title(mediaType, tmdbId, full, error)
                         : watch_.title(mediaType, bj::ToString(tmdbId),
                                        BJ_POSTER_WIDTH, full, error);
            if (!ok) {
                LOGF("[detail] %s %lld: %s", mediaType.c_str(),
                     (long long)tmdbId, error.c_str());
                return;
            }
            pool_.post([this, full, itemId] {
                if (screen_ == Screen::Detail && detailItem_.id == itemId) {
                    detailItem_ = full;
                }
            });
        });

        pool_.submit([this, itemId, mediaType, tmdbId, viaSeerr] {
            std::string error;
            std::vector<JfItem> like;
            if (viaSeerr) {
                like = seerr_.recommendations(mediaType, tmdbId, error);
            } else {
                watch_.recommendations(mediaType, bj::ToString(tmdbId),
                                       BJ_POSTER_WIDTH, like, error);
            }
            if (like.empty()) return;
            pool_.post([this, like, itemId] {
                if (screen_ == Screen::Detail && detailItem_.id == itemId) {
                    detailSimilar_ = like;
                }
            });
        });
        return;
    }

    pool_.submit([this, itemId] {
        JfItem full;
        std::string error;
        if (!client_.itemDetailsFull(itemId, full, error)) return;
        pool_.post([this, full, itemId] {
            if (screen_ == Screen::Detail && detailItem_.id == itemId) {
                detailItem_ = full;
            }
        });
    });

    // Its own request: a row at the foot of the page should not hold the
    // page up. The library's answer and TMDB's are merged, playable first.
    configureWatch();
    const std::string outsideId = detailItem_.tmdbId;
    const std::string kind = (detailItem_.type == "Series") ? "tv" : "movie";
    const bool viaSeerr = seerr_.configured();
    const bool viaTmdb  = watch_.complete();

    pool_.submit([this, itemId, outsideId, kind, viaSeerr, viaTmdb] {
        std::string error;
        std::vector<JfItem> like = client_.similar(itemId, error);

        if (!outsideId.empty() && (viaSeerr || viaTmdb)) {
            std::vector<JfItem> wider;
            if (viaSeerr) {
                wider = seerr_.recommendations(kind, bj::ParseDigits(outsideId),
                                               error);
            } else {
                watch_.recommendations(kind, outsideId, BJ_POSTER_WIDTH, wider,
                                       error);
            }
            for (size_t i = 0; i < wider.size(); ++i) {
                bool already = false;
                for (size_t k = 0; k < like.size(); ++k) {
                    // The library's copy wins: it can be played.
                    if (!wider[i].tmdbId.empty() &&
                        wider[i].tmdbId == like[k].tmdbId) { already = true; break; }
                    if (wider[i].name == like[k].name &&
                        wider[i].productionYear == like[k].productionYear) {
                        already = true;
                        break;
                    }
                }
                if (!already) like.push_back(wider[i]);
            }
        }

        if (like.empty()) return;
        pool_.post([this, like, itemId] {
            if (screen_ == Screen::Detail && detailItem_.id == itemId) {
                detailSimilar_ = like;
            }
        });
    });
}

void App::startPlayback(const JfItem& item, bool fromStart)
{
    const bool sameItem = (item.id == playingItem_.id);
    stopPlayback();

    // A seek or track change keeps the selection; a new film resets it.
    if (!sameItem) {
        playSourceIndex_   = 0;
        playAudioIndex_    = -1;
        playSubtitleIndex_ = -1;
        subtitleCues_.clear();
        subtitleCueHint_ = 0;
        ++subtitleRequestId_;
    }
    playerMenuOpen_ = false;
    playerMenuTab_  = 0;
    playerMenuRow_  = 0;
    upNextShown_    = false;
    if (lastInputMs_ == 0) lastInputMs_ = Platform::NowMs();

    // A new episode of a series starts on the tracks chosen for it before.
    // A restart of the same one keeps the indices it already has.
    pendingTracksSet_ = false;
    if (!sameItem && !item.seriesId.empty()) {
        if (const TrackChoice* choice = Profiles::Current().tracksFor(item.seriesId)) {
            pendingTracks_    = *choice;
            pendingTracksSet_ = true;
        }
    }

    playingItem_ = item;
    player_.reset(new Player());

    // A track is not a short film. No demuxer, no video decoder, no seeking,
    // and the server hands over the file rather than transcoding it.
    if (IsTrack(item)) {
        std::string audioError;
        if (!player_->openAudio(client_, item.id,
                                (double)item.runtimeSeconds(), audioError)) {
            toast(audioError.empty() ? "Could not start this track" : audioError);
            player_.reset();
            return;
        }
        screen_ = Screen::Playing;
        endHandled_ = false;
        controlsUntilMs_ = 0;
        lastProgressReportMs_ = Platform::NowMs();
        // No demuxing either way, so the server calls it a direct stream.
        client_.reportPlaybackStart(item.id, std::string(),
                                    JellyfinClient::PlayMethod::DirectStream);
        loadLyrics(item);
        LOGF("[music] playing %s", item.name.c_str());
        return;
    }

    // Pick up where the server says this was left, unless asked not to.
    const double startSeconds = fromStart ? 0.0 : (double)item.resumeSeconds();
    if (startSeconds > 0.0) {
        LOGF("[player] resuming at %d seconds", (int)startSeconds);
    }

    std::string error;
    // 0 on either side means "no ceiling", so it cannot win a min().
    int height = Profiles::Current().playbackHeight;
    if (kPlaybackMaxHeight > 0 && (height <= 0 || height > kPlaybackMaxHeight)) {
        height = kPlaybackMaxHeight;
    }
    JellyfinClient::PlaybackRequest request;
    request.audioIndex = playAudioIndex_;
    // Text tracks are drawn here; only bitmap ones are burned in.
    request.subtitleIndex = -2;
    if (playSubtitleIndex_ >= 0) {
        const JfMediaSource* source = playPlan_.source();
        const JfStream* stream = source ? source->streamAt(playSubtitleIndex_) : nullptr;
        if (stream && !stream->isText) request.subtitleIndex = playSubtitleIndex_;
    }
    if (playSourceIndex_ > 0 && playSourceIndex_ < (int)playPlan_.sources.size()) {
        request.mediaSourceId = playPlan_.sources[(size_t)playSourceIndex_].id;
    }
    if (pendingTracksSet_ && playAudioIndex_ < 0) {
        request.audioLanguage = pendingTracks_.audioLanguage;
    }
    if (!player_->open(client_, item.id, height, startSeconds, request, error)) {
        toast(error.empty() ? "Could not start playback" : error);
        player_.reset();
        return;
    }

    screen_ = Screen::Playing;
    endHandled_ = false;
    controlsUntilMs_ = Platform::NowMs() + 3000;
    statFrames_ = 0;
    statConvertMs_ = statUploadMs_ = 0.0;
    // The loop counters run the whole time the app is up.
    statLoops_ = 0;
    statDrawMs_ = statPresentSumMs_ = 0.0;
    statLastLogMs_ = 0;
    lastProgressReportMs_ = Platform::NowMs();
    client_.reportPlaybackStart(item.id, playPlan_.playSessionId,
                                currentPlayMethod());
    LOGF("[player] opening %s at up to %dp", item.name.c_str(), height);
#if defined(_XBOX) && !defined(_XENON)
    Platform::LogMemory("before playback");
#endif
}

// What the server is actually doing for this stream. The dashboard and
// every reporting plugin read this, so reporting a transcode that is not
// happening misleads all of them.
JellyfinClient::PlayMethod App::currentPlayMethod() const
{
    if (player_ && player_->audioOnly()) {
        return JellyfinClient::PlayMethod::DirectStream;
    }
    if (playPlan_.directPlay) return JellyfinClient::PlayMethod::DirectPlay;
    // Uncapped, the URL asks for a stream copy and the server remuxes rather
    // than re-encodes, which is a direct stream by Jellyfin's reckoning. A
    // height cap is what actually puts the encoder to work.
    const int cap = Profiles::Current().playbackHeight;
    return (cap <= 0) ? JellyfinClient::PlayMethod::DirectStream
                      : JellyfinClient::PlayMethod::Transcode;
}

void App::stopPlayback()
{
    if (!player_) return;
    if (!publishedTrackId_.empty()) {
        publishedTrackId_.clear();
        Platform::PlaybackStopped();
    }

    // Absolute position in the film: a resumed stream starts partway in.
    const double position = player_->startOffsetSeconds() + player_->positionSeconds();
    client_.reportPlaybackStopped(playingItem_.id, playPlan_.playSessionId,
                                  (int64_t)(position * 10000000.0));

    player_->close();
    player_.reset();

    for (SDL_Texture*& texture : videoTextures_) {
        if (texture) { SDL_DestroyTexture(texture); texture = nullptr; }
    }
    videoTexture_ = nullptr;
    videoTextureIndex_ = 0;
    videoWidth_ = videoHeight_ = 0;
    haveVideoFrame_ = false;
}

// A seek restarts the stream, so five presses should cost one request.
void App::seekBy(int deltaSeconds)
{
    if (!player_) return;

    const double current = (seekTargetSeconds_ >= 0.0)
        ? seekTargetSeconds_
        : player_->startOffsetSeconds() + player_->positionSeconds();

    double target = current + deltaSeconds;
    if (target < 0.0) target = 0.0;

    const double duration = playingItem_.runtimeSeconds();
    if (duration > 0.0 && target > duration - 5.0) target = duration - 5.0;

    seekTargetSeconds_ = target;
    seekApplyAtMs_     = Platform::NowMs() + 700;
    controlsUntilMs_   = Platform::NowMs() + 4000;
}

void App::applyPendingSeek()
{
    if (seekTargetSeconds_ < 0.0) return;
    if (Platform::NowMs() < seekApplyAtMs_) return;

    JfItem target = playingItem_;
    target.resumeTicks = (int64_t)(seekTargetSeconds_ * 10000000.0);
    seekTargetSeconds_ = -1.0;

    LOGF("[player] seeking to %d seconds",
         (int)(target.resumeTicks / 10000000));
    startPlayback(target, false);
}

// ------------------------------------------------------------------ music

void App::playQueue(const std::vector<JfItem>& tracks, int from)
{
    queue_ = tracks;
    queueOrder_.clear();
    for (size_t i = 0; i < queue_.size(); ++i) queueOrder_.push_back((int)i);

    if (queueShuffle_ && queue_.size() > 1) {
        // The track that was picked stays first; the rest are dealt out
        // behind it, so shuffling from a song does not skip that song.
        uint32_t seed = (uint32_t)Platform::NowMs();
        for (size_t i = queueOrder_.size() - 1; i > 0; --i) {
            seed = seed * 1664525u + 1013904223u;
            const size_t j = seed % (uint32_t)(i + 1);
            std::swap(queueOrder_[i], queueOrder_[j]);
        }
        for (size_t i = 0; i < queueOrder_.size(); ++i) {
            if (queueOrder_[i] != from) continue;
            std::swap(queueOrder_[0], queueOrder_[i]);
            break;
        }
        queuePos_ = 0;
    } else {
        queuePos_ = (from >= 0 && from < (int)queue_.size()) ? from : 0;
    }

    if (queue_.empty()) return;
    startPlayback(queue_[(size_t)queueOrder_[(size_t)queuePos_]], true);
}

// False at the end of the queue, which stops playback rather than looping.
bool App::advanceQueue(int step)
{
    if (queue_.empty()) return false;

    int next = queuePos_ + step;
    if (next < 0) next = queueRepeat_ ? (int)queue_.size() - 1 : 0;
    if (next >= (int)queue_.size()) {
        if (!queueRepeat_) return false;
        next = 0;
    }
    queuePos_ = next;
    // Only a track someone asked for takes the screen: the next one in a
    // queue should not pull them off whatever they are reading.
    const Screen was = screen_;
    startPlayback(queue_[(size_t)queueOrder_[(size_t)queuePos_]], true);
    if (was != Screen::Playing) screen_ = was;
    return true;
}

void App::drawNowPlaying()
{
    const int bodyTop    = kTopBarHeight + 16;
    const int bodyBottom = logicalH_ -
        (hintBarShown() ? kHintBarHeight + 16 : 20);
    const int room       = bodyBottom - bodyTop;
    const bool sideBySide = logicalW_ > logicalH_;

    const bool touch      = SchemeIsTouch(inputScheme_);
    const int  smallSide  = touch ? 78 : 52;
    const int  bigSide    = touch ? 104 : 68;

    const int stackBelow = 26 + 56 + 46 + 18 + 52 + bigSide + 26;
    // Reserved before the block is placed, or it centers against nothing.
    const int panelWanted = kQueueRowHeight * 4 + 30;

    int cover, coverX, coverY, columnX, columnW, columnTop;
    if (sideBySide) {
        cover = room;
        if (cover > logicalW_ / 3) cover = logicalW_ / 3;
        coverX    = 72;
        coverY    = bodyTop + (room - cover) / 2;
        columnX   = coverX + cover + 56;
        columnW   = logicalW_ - columnX - 72;
        const int spare = room - stackBelow - panelWanted;
        columnTop = bodyTop + (spare > 0 ? spare / 2 : 0);
    } else {
        const int margin = 48;
        cover = logicalW_ - margin * 2;
        const int tallest = room - stackBelow - panelWanted;
        if (cover > tallest) cover = tallest;
        coverX    = (logicalW_ - cover) / 2;
        coverY    = bodyTop + 16;
        columnX   = margin;
        columnW   = logicalW_ - margin * 2;
        columnTop = coverY + cover + 36;
    }
    if (cover < 96) cover = 96;
    if (coverY < bodyTop) coverY = bodyTop;
    if (columnTop < bodyTop) columnTop = bodyTop;

    const SDL_Rect box = { coverX, coverY, cover, cover };
    render_.fillRoundedRect(box, 12, Palette::Panel);
    const bool ownArt = playingItem_.albumId.empty();
    const std::string artId = ownArt ? playingItem_.id : playingItem_.albumId;
    if (SDL_Texture* tex = art_->get(artId,
                                     ownArt ? playingItem_.primaryTag : std::string(),
                                     cover, cover)) {
        render_.drawTextureCover(tex, box);
    }

    const Align align = sideBySide ? Align::Left : Align::Center;
    const int textX = sideBySide ? columnX : logicalW_ / 2;
    int y = columnTop;

    if (!playingItem_.album.empty()) {
        render_.drawTextClipped(playingItem_.album, textX, y, columnW,
                                FontSize::Small, Palette::TextDim, align);
        y += 26;
    }
    render_.drawTextClipped(playingItem_.name, textX, y, columnW,
                            FontSize::Huge, Palette::Text, align);
    y += 56;
    if (!playingItem_.albumArtist.empty()) {
        // Secondary, not a second accent beside the purple.
        render_.drawTextClipped(playingItem_.albumArtist, textX, y, columnW,
                                FontSize::Title, Palette::TextDim, align);
        y += 46;
    }

    y += 18;

    const double position = player_ ? player_->positionSeconds() : 0.0;
    const double duration = (double)playingItem_.runtimeSeconds();

    auto clock = [](double seconds) {
        if (seconds < 0) seconds = 0;
        const int total = (int)seconds;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
        return std::string(buf);
    };

    const SDL_Rect track = { columnX, y, columnW, 6 };
    // A 6 pixel bar is not a target, so the zone is the band around it.
    if (player_ && player_->audioSeekable()) {
        noteZone({ track.x, track.y - 24, track.w, 54 }, HitZone::Kind::Seek, 0);
    }
    render_.fillRoundedRect(track, 3, Palette::PanelHi);
    if (duration > 0.0) {
        SDL_Rect filled = track;
        const double fraction = position / duration;
        filled.w = (int)(track.w * (fraction > 1.0 ? 1.0 : fraction) + 0.5);
        if (filled.w > 0) render_.fillRoundedRect(filled, 3, Palette::Accent);
    }
    // Body, not Small: under a Huge title the clocks read as a footnote.
    render_.drawText(clock(position), track.x, y + 14, FontSize::Body,
                     Palette::Text);
    if (duration > 0.0) {
        render_.drawText(clock(duration - position).insert(0, "-"),
                         track.x + track.w, y + 14, FontSize::Body,
                         Palette::TextDim, Align::Right);
    }
    y += 58;

    const bool paused = player_ && player_->paused();
    struct Control {
        const char* label;
        const char* icon;
        Action      action;
        bool        primary;
        bool        on;
    };
    const Control controls[] = {
        { "Shuffle", Icon::Shuffle,  Action::Options,  false, queueShuffle_ },
        { "Prev",    Icon::Previous, Action::PageUp,   false, false },
        { paused ? "Play" : "Pause", paused ? Icon::Play : Icon::Pause,
                                     Action::Accept,   true,  false },
        { "Next",    Icon::Next,     Action::PageDown, false, false },
        { "Repeat",  Icon::Repeat,   Action::Refresh,  false, queueRepeat_  },
    };

    const int small = smallSide;
    const int big   = bigSide;
    const int gap   = 14;
    // Square with a glyph, wide enough for the word without one.
    auto controlWidth = [&](const Control& c) {
        const int side = c.primary ? big : small;
        if (c.icon) return side;
        return render_.textWidth(c.label, FontSize::Small) + 34;
    };

    int width = -gap;
    for (const Control& c : controls) width += controlWidth(c) + gap;
    // Under the bar on a wide screen, centered under everything on a narrow.
    int x = sideBySide ? columnX : (logicalW_ - width) / 2;
    if (x < 20) x = 20;

    const int glyph = small - 16;

    for (const Control& c : controls) {
        const int w = controlWidth(c);
        const int h = c.primary ? big : small;
        const SDL_Rect button = { x, y + (big - h) / 2, w, h };
        if (hasPointer()) noteZone(button, c.action);
        drawTransportButton(button, c.icon, c.label, c.primary, c.on,
                            c.primary ? glyph + 16 : glyph);
        x += w + gap;
    }

    const int panelTop = y + big + 26;
    if (nowPlayingPanel_ == NowPlayingPanel::Lyrics) {
        drawLyrics(columnX, panelTop, columnW, bodyBottom - 22);
    } else {
        drawQueuePanel(columnX, panelTop, columnW, bodyBottom - 22);
    }
    // Two dots, so it is clear there is something the other way. Drawn for a
    // pad as well: up and down reach it there.
    if (!lyrics_.empty() || queue_.size() > 1) {
        drawPanelDots(sideBySide ? columnX + columnW / 2 : logicalW_ / 2,
                      bodyBottom - 12);
    }

    drawSeekFlash();
}

// Follows the clock where the file carries timings, scrolls where not.
void App::drawLyrics(int x, int top, int width, int bottom)
{
    const int lineHeight = render_.lineHeight(FontSize::Body) + 10;
    const int visible = (bottom - top) / lineHeight;
    if (visible < 3) return;

    const double position = player_ ? player_->positionSeconds() : 0.0;

    // Timed files are in order, so this is a walk rather than a search.
    int current = -1;
    for (size_t i = 0; i < lyrics_.size(); ++i) {
        if (lyrics_[i].start < 0.0 || lyrics_[i].start > position) break;
        current = (int)i;
    }

    // A third of the way down, leaving room to read ahead.
    int first = (current < 0) ? 0 : current - visible / 3;
    if (first > (int)lyrics_.size() - visible) first = (int)lyrics_.size() - visible;
    if (first < 0) first = 0;

    for (int i = first; i < (int)lyrics_.size(); ++i) {
        const int y = top + (i - first) * lineHeight;
        if (y + lineHeight > bottom) break;

        const bool sung = (i == current);
        render_.drawTextClipped(lyrics_[(size_t)i].text, x, y, width,
                                FontSize::Body,
                                sung ? Palette::Text : Palette::TextDim);
    }
}

void App::loadLyrics(const JfItem& track)
{
    lyrics_.clear();
    lyricsForId_   = track.id;
    queueScrollPx_ = 0.0f;

    const std::string itemId = track.id;
    const int requestId = ++lyricsRequestId_;
    pool_.submit([this, itemId, requestId] {
        std::vector<JellyfinClient::JfLyricLine> found = client_.lyrics(itemId);
        pool_.post([this, found, requestId] {
            if (requestId != lyricsRequestId_) return;
            lyrics_ = found;
            if (lyrics_.empty() && nowPlayingPanel_ == NowPlayingPanel::Lyrics) {
                nowPlayingPanel_ = NowPlayingPanel::Queue;
            }
        });
    });
}

void App::drawQueuePanel(int x, int top, int width, int bottom)
{
    if (queue_.size() < 2) return;

    constexpr int kRowHeight = kQueueRowHeight;
    if (bottom - top < kRowHeight * 2 + 30) return;   // no room worth using

    render_.drawText("Playlist", x, top, FontSize::Small, Palette::TextDim);
    {
        char place[64];
        std::snprintf(place, sizeof(place), "%d of %lu", queuePos_ + 1,
                      (unsigned long)queue_.size());
        render_.drawText(place, x + width, top, FontSize::Small,
                         Palette::TextDim, Align::Right);
    }
    top += 26;

    const SDL_Rect clip = { x - 8, top, width + 16, bottom - top };
    clipZones(&clip);

    const int total = (int)queue_.size() - 1;
    const float maxScroll =
        (float)std::max(0, total * kRowHeight - (bottom - top));
    if (queueScrollPx_ > maxScroll) queueScrollPx_ = maxScroll;

    int drawn = 0;
    for (int i = 0; i < (int)queue_.size(); ++i) {
        if (i == queuePos_) continue;

        const int rowY = top + drawn * kRowHeight - (int)queueScrollPx_;
        ++drawn;
        if (rowY + kRowHeight < top) continue;
        if (rowY > bottom) break;

        const JfItem& track = queue_[(size_t)queueOrder_[(size_t)i]];
        const SDL_Rect row = { x, rowY, width, kRowHeight - 4 };
        if (SchemeIsTouch(inputScheme_)) {
            noteZone(row, HitZone::Kind::QueueRow, i);
        }
        if (isPressed(row)) {
            render_.fillRoundedRect(row, kButtonRadius, Palette::PanelHi);
        }

        // Behind or ahead, which is what tells someone where they are.
        const Color ink = (i < queuePos_) ? Palette::PanelHi : Palette::TextDim;

        const int lengthW = 60;
        render_.drawTextClipped(track.name, x + 12, rowY + 8,
                                width - lengthW - 28, FontSize::Body, ink);
        const int seconds = track.runtimeSeconds();
        if (seconds > 0) {
            char length[16];
            std::snprintf(length, sizeof(length), "%d:%02d",
                          seconds / 60, seconds % 60);
            render_.drawText(length, x + width - 12, rowY + 10, FontSize::Small,
                             ink, Align::Right);
        }
    }

    clipZones(nullptr);
}

void App::drawPanelDots(int cx, int y)
{
    const bool lyrics = (nowPlayingPanel_ == NowPlayingPanel::Lyrics);
    for (int i = 0; i < 2; ++i) {
        const SDL_Rect dot = { cx - 11 + i * 14, y, 7, 7 };
        render_.fillRoundedRect(dot, 3,
            (i == (lyrics ? 1 : 0)) ? Palette::Accent : Palette::PanelHi);
    }
}

void App::handleNowPlayingAction(Action action)
{
    switch (action) {
        case Action::Accept:
            if (player_) player_->setPaused(!player_->paused());
            return;
        case Action::Right:
            if (player_) player_->seekAudio(player_->positionSeconds() + 10.0);
            return;
        case Action::Left:
            if (player_) player_->seekAudio(player_->positionSeconds() - 10.0);
            return;
        case Action::PageDown:
            if (!advanceQueue(1)) { stopPlayback(); screen_ = lastList_; }
            return;
        case Action::PageUp:
            advanceQueue(-1);
            return;
        case Action::Options:
            queueShuffle_ = !queueShuffle_;
            toast(queueShuffle_ ? "Shuffle on" : "Shuffle off");
            return;
        case Action::Refresh:
            queueRepeat_ = !queueRepeat_;
            toast(queueRepeat_ ? "Repeat on" : "Repeat off");
            return;
        case Action::Up:
        case Action::Down:
            // The only way to the other panel without a finger to swipe.
            if (lyrics_.empty() && queue_.size() < 2) return;
            nowPlayingPanel_ = (nowPlayingPanel_ == NowPlayingPanel::Queue)
                             ? NowPlayingPanel::Lyrics
                             : NowPlayingPanel::Queue;
            return;
        case Action::Back:
            stopPlayback();
            screen_ = lastList_;
            return;
        default:
            return;
    }
}

// The end of an episode leads into the next one.
void App::handlePlaybackEnded()
{
    if (endHandled_) return;
    endHandled_ = true;

    const JfItem finished = playingItem_;

    // Whatever happens next, this one has been watched.
    const std::string finishedId = finished.id;
    pool_.submit([this, finishedId] { client_.markPlayed(finishedId, true); });
    detailItem_.played = true;

    if (IsTrack(finished)) {
        if (advanceQueue(1)) return;
        stopPlayback();
        screen_ = lastList_;
        return;
    }

    if (finished.seriesId.empty()) {
        // A film: back to where it was started from.
        stopPlayback();
        screen_ = Screen::Detail;
        return;
    }

    const std::string seriesId = finished.seriesId;
    const std::string seasonId = finished.seasonId;

    pool_.submit([this, seriesId, seasonId, finishedId] {
        std::string error;
        std::vector<JfItem> episodes = client_.episodes(seriesId, seasonId, error);

        JfItem next;
        for (size_t i = 0; i + 1 < episodes.size(); ++i) {
            if (episodes[i].id == finishedId) { next = episodes[i + 1]; break; }
        }

        // The last of a season leads into the first of the next one.
        if (next.id.empty() && !episodes.empty() &&
            episodes.back().id == finishedId) {
            std::vector<JfItem> seasons = client_.seasons(seriesId, error);
            for (size_t i = 0; i + 1 < seasons.size(); ++i) {
                if (seasons[i].id != seasonId) continue;
                std::vector<JfItem> following =
                    client_.episodes(seriesId, seasons[i + 1].id, error);
                if (!following.empty()) next = following.front();
                break;
            }
        }

        pool_.post([this, next] {
            // Whatever comes next, this stream is finished: the server can
            // stop, and a console can have its memory back.
            stopPlayback();
            if (next.id.empty()) {
                toast("That was the last episode");
                screen_ = Screen::Detail;
                return;
            }
            upNext_      = next;
            upNextShown_ = true;
            const uint64_t now = Platform::NowMs();
            const bool awake = now - lastInputMs_ < kStillWatchingMs;
            upNextDeadlineMs_ = (Profiles::Current().autoplayNext && awake)
                              ? now + kUpNextCountdownMs : 0;
            LOGF("[player] up next: %s%s", next.name.c_str(),
                 upNextDeadlineMs_ ? "" : ", waiting to be asked");
        });
    });
}

void App::playUpNext()
{
    if (!upNextShown_) return;
    const JfItem next = upNext_;
    upNextShown_ = false;
    LOGF("[player] continuing with %s", next.name.c_str());
    detailItem_ = next;
    startPlayback(next, true);
}

void App::cancelUpNext()
{
    upNextShown_ = false;
    // The page of the one that is next, since that is where a person who
    // stopped here would carry on from.
    detailStack_.clear();
    openDetailItem(upNext_);
}

void App::drawUpNext()
{
    render_.clear(Palette::Background);
    const uint64_t now = Platform::NowMs();

    // Sized from the screen: 480 lines on the oldest machine, overscan and
    // all, has to hold it too.
    const int margin = std::max(40, logicalW_ / 16);
    const int width  = std::min(logicalW_ - margin * 2, 1000);
    const int left   = (logicalW_ - width) / 2;

    // A still beside the words where there is room for both, above them
    // where there is not.
    const bool beside = width >= 760;
    const int stillW = beside ? width * 2 / 5 : width;
    const int stillH = (stillW * 9) / 16;

    // Centred top to bottom: the block is about the still's height plus the
    // buttons under it, and the screen around it is otherwise empty.
    const int blockH = render_.lineHeight(FontSize::Small) + 12 +
                       (beside ? stillH + 24 + 56 : stillH * 2 / 3 + 260);
    int y = std::max(kTopBarHeight / 2, (logicalH_ - blockH) / 2);

    render_.drawText("Up next", left, y, FontSize::Small, Palette::Accent);
    y += render_.lineHeight(FontSize::Small) + 12;
    const SDL_Rect still = { left, y, stillW, beside ? stillH : stillH * 2 / 3 };
    render_.fillRoundedRect(still, 8, Palette::Panel);
    if (SDL_Texture* tex = art_->get(upNext_.id, upNext_.primaryTag,
                                     still.w, still.h, upNext_.artUrl)) {
        render_.drawTextureCover(tex, still);
    }

    const int textX = beside ? left + stillW + 32 : left;
    const int textW = beside ? width - stillW - 32 : width;
    int ty = beside ? y : y + still.h + 20;

    if (!upNext_.seriesName.empty()) {
        render_.drawTextClipped(upNext_.seriesName, textX, ty, textW,
                                FontSize::Body, Palette::TextDim);
        ty += render_.lineHeight(FontSize::Body) + 4;
    }
    std::string title = upNext_.name;
    if (upNext_.indexNumber > 0) {
        title = "S" + bj::ToString(upNext_.parentIndexNumber) + ":E" +
                bj::ToString(upNext_.indexNumber) + "  " + title;
    }
    ty += render_.drawTextWrapped(title, textX, ty, textW, FontSize::Title,
                                  Palette::Text, 2);
    ty += 10;
    if (!upNext_.overview.empty() && logicalH_ > 600) {
        ty += render_.drawTextWrapped(upNext_.overview, textX, ty, textW,
                                      FontSize::Small, Palette::TextDim, 3);
        ty += 10;
    }

    // How long is left, as words and as a bar running down to nothing.
    std::string when;
    if (upNextDeadlineMs_ != 0) {
        const uint64_t left_ms = upNextDeadlineMs_ > now ? upNextDeadlineMs_ - now : 0;
        when = "Starting in " + bj::ToString((int)((left_ms + 999) / 1000));
        const SDL_Rect bar = { textX, ty + render_.lineHeight(FontSize::Body) + 8,
                               textW, 4 };
        render_.fillRoundedRect(bar, 2, Palette::PanelHi);
        SDL_Rect fill = bar;
        fill.w = (int)((double)bar.w * (double)left_ms / (double)kUpNextCountdownMs);
        if (fill.w > 0) render_.fillRoundedRect(fill, 2, Palette::Accent);
    } else {
        when = Profiles::Current().autoplayNext ? "Still watching?"
                                                : "Ready when you are";
    }
    render_.drawText(when, textX, ty, FontSize::Body, Palette::Text);
    ty += render_.lineHeight(FontSize::Body) + 28;

    const int bw = 180, bh = 56, gap = 16;
    const int by = std::max(ty, beside ? y + stillH + 24 : ty);
    const SDL_Rect play   = { textX, by, bw, bh };
    const SDL_Rect cancel = { textX + bw + gap, by, bw, bh };
    noteZone(play,   Action::Accept);
    noteZone(cancel, Action::Back);
    // The filled one is what A does; an outline on top only muddies it.
    drawButton(play,   "Play now", true,  false);
    drawButton(cancel, "Not now",  false, false);
}

void App::rememberTracks()
{
    if (playingItem_.seriesId.empty()) return;
    const JfMediaSource* source = playPlan_.source();
    if (!source) return;

    TrackChoice choice;
    choice.seriesId = playingItem_.seriesId;
    if (const JfStream* audio = source->streamAt(playAudioIndex_)) {
        choice.audioLanguage = audio->language;
    }
    if (playSubtitleIndex_ < 0) {
        choice.subtitlesOff = true;
    } else if (const JfStream* sub = source->streamAt(playSubtitleIndex_)) {
        choice.subtitleLanguage = sub->language;
        choice.subtitleForced   = sub->isForced;
    }
    Profiles::Update(ApplyTrackChoice, &choice);
}

bool App::applyRememberedSubtitles(const JellyfinClient::PlaybackPlan& plan)
{
    if (pendingTracks_.subtitlesOff) return true;   // off stays off
    if (pendingTracks_.subtitleLanguage.empty()) return false;

    const JfMediaSource* source = plan.source();
    if (!source) return false;
    // Text only: a bitmap track is burned into the picture, and asking for
    // one here would restart the stream that has only just begun.
    const JfStream* best = nullptr;
    for (const JfStream* stream : source->ofType("Subtitle")) {
        if (!stream->isText) continue;
        if (stream->language != pendingTracks_.subtitleLanguage) continue;
        if (!best || stream->isForced == pendingTracks_.subtitleForced) best = stream;
    }
    if (!best) return false;
    playSubtitleIndex_ = best->index;
    loadSubtitleTrack(best->index);
    LOGF("[player] subtitles %s, as chosen for this series",
         pendingTracks_.subtitleLanguage.c_str());
    return true;
}

void App::handlePlayerAction(Action action)
{
    if (upNextShown_) {
        if (action == Action::Accept) playUpNext();
        else if (action == Action::Back) cancelUpNext();
        return;
    }
    controlsUntilMs_ = Platform::NowMs() + 4000;

    if (playerMenuOpen_) { handlePlayerMenuAction(action); return; }

    switch (action) {
        case Action::Options:
            if (!playPlan_.sources.empty()) {
                playerMenuOpen_ = true;
                playerMenuTab_  = 0;
                playerMenuRow_  = 0;
            }
            return;
        case Action::Back:
            stopPlayback();
            screen_ = Screen::Detail;
            break;
        case Action::Accept:
            if (player_) player_->setPaused(!player_->paused());
            break;
        case Action::Left:      seekBy(-10);  break;
        case Action::Right:     seekBy(10);   break;
        case Action::PageUp:    seekBy(-60);  break;
        case Action::PageDown:  seekBy(60);   break;
        case Action::Up:        seekBy(300);  break;
        case Action::Down:      seekBy(-300); break;
        default:
            break;
    }
}

bool App::updateVideoTexture()
{
    if (!player_) return false;

    if (!player_->nextFrame(currentVideoFrame_)) return false;
    if (!currentVideoFrame_.valid()) return false;
    haveVideoFrame_ = true;

    const Nv12Frame& frame = currentVideoFrame_;

#ifdef __WIIU__
    if (gx2Ready_) {
        ++statFrames_;
        const uint64_t now = Platform::NowMs();
        if (statLastLogMs_ == 0) statLastLogMs_ = now;
        if (settings_.diagnostics && now - statLastLogMs_ >= 2000 && statFrames_ > 0) {
            const int decMs = player_ ? player_->takeDecodeMs() : 0;
            const int decFr = player_ ? player_->takeDecodeFrames() : 0;
            LOGF("[player] %d frames in %lums: decode %s copy %s flush %s draw %s "
                 "present %s, queue %d, segments %d, decoded %d, dropped %d",
                 statFrames_, (unsigned long)(now - statLastLogMs_),
                 bj::ToString(decFr > 0 ? (double)decMs / decFr : 0.0, 1).c_str(),
                 bj::ToString(gx2Video_.lastCopyMs(), 1).c_str(),
                 bj::ToString(gx2Video_.lastFlushMs(), 1).c_str(),
                 bj::ToString(gx2Video_.lastDrawMs(), 1).c_str(),
                 bj::ToString(statPresentMs_, 1).c_str(),
                 player_->queuedFrames(), player_->bufferedSegments(),
                 player_->decodedFrames(), player_->droppedFrames());
            statFrames_ = 0;
            statLastLogMs_ = now;
        }
        return true;
    }
#endif

    // Only when the stream's size changes, which is once per item.
    if (frame.width != videoWidth_ || frame.height != videoHeight_ ||
        !videoTextures_[0]) {
        for (SDL_Texture*& texture : videoTextures_) {
            if (texture) { SDL_DestroyTexture(texture); texture = nullptr; }
        }
        videoUploadsYuv_ = kPreferYuvUpload && RendererTakesYuv(sdl_);
        const Uint32 format = videoUploadsYuv_ ? kVideoYuvFormat : kVideoRgbFormat;

        for (SDL_Texture*& texture : videoTextures_) {
            // A format the renderer advertises. Any other and SDL keeps a
            // shadow texture and converts on unlock: 88ms a frame, not 3ms.
            texture = SDL_CreateTexture(sdl_, format,
                                        SDL_TEXTUREACCESS_STREAMING,
                                        frame.width, frame.height);
            if (!texture) {
                LOGF("[player] could not create a %dx%d texture: %s",
                     frame.width, frame.height, SDL_GetError());
                return false;
            }
        }
        videoTextureIndex_ = 0;
        videoWidth_  = frame.width;
        videoHeight_ = frame.height;

        // From SDL's own masks, not an assumption about endianness.
        int bpp = 0;
        Uint32 rMask = 0, gMask = 0, bMask = 0, aMask = 0;
        if (!SDL_ISPIXELFORMAT_FOURCC(format) &&
            SDL_PixelFormatEnumToMasks(format, &bpp, &rMask, &gMask, &bMask, &aMask)) {
            videoBytes_ = PixelBytesFromMasks(rMask, gMask, bMask, aMask);
            LOGV("[player] pixel bytes r=%d g=%d b=%d a=%d",
                 videoBytes_.r, videoBytes_.g, videoBytes_.b, videoBytes_.a);
        }
        LOGV("[player] %d video textures of %dx%d, %s",
             kVideoTextureCount, frame.width, frame.height,
             videoUploadsYuv_ ? "YUV planes, GPU converts"
#if defined(BJ_VIDEO_YUY2)
                              : "YUY2, GPU converts");
#else
                              : "RGB, CPU converts");
#endif
    }

    // Write to the next texture in the rotation, not the one on screen.
    videoTextureIndex_ = (videoTextureIndex_ + 1) % kVideoTextureCount;
    SDL_Texture* target = videoTextures_[videoTextureIndex_];

    if (videoUploadsYuv_) {
        // SDL's YUV shader converts, so the CPU only copies: 1.5 bytes a
        // pixel against the 4 an RGB conversion writes.
        const uint64_t uploadStart = Platform::NowMs();
        const uint8_t* uPlane = frame.chroma.data();
        const uint8_t* vPlane = uPlane + frame.vPlaneOffset();
        const int result = SDL_UpdateYUVTexture(target, nullptr,
                                                frame.luma.data(), frame.lumaStride,
                                                uPlane, frame.chromaStride,
                                                vPlane, frame.chromaStride);
        if (result != 0) {
            LOGF("[player] YUV upload failed: %s", SDL_GetError());
            return false;
        }

        videoTexture_ = target;
        statUploadMs_ += (double)(Platform::NowMs() - uploadStart);
        ++statFrames_;
        logPlaybackStats();
        return true;
    }

    // Convert into ordinary memory, then hand the texture one sequential
    // copy. Mapped texture memory is write-combined, which makes the
    // conversion's scattered byte writes much more expensive than the extra
    // bulk copy costs.
#if defined(BJ_VIDEO_YUY2)
    const int stagingStride = frame.width * 2;
#else
    const int stagingStride = frame.width * 4;
#endif
    const size_t stagingBytes = (size_t)stagingStride * frame.height;
    if (videoStaging_.size() != stagingBytes) videoStaging_.resize(stagingBytes);

    const uint64_t convertStart = Platform::NowMs();
#if defined(BJ_VIDEO_YUY2)
    PackNv12ToYuy2(frame, videoStaging_.data(), stagingStride);
#else
    videoConverter_.convert(frame, videoStaging_.data(), stagingStride,
                            ColorSpaceForHeight(frame.height), videoBytes_);
#endif
    const uint64_t convertEnd = Platform::NowMs();

    void* pixels = nullptr;
    int pitch = 0;
    if (SDL_LockTexture(target, nullptr, &pixels, &pitch) != 0) return false;

    if (pitch == stagingStride) {
        std::memcpy(pixels, videoStaging_.data(), stagingBytes);
    } else {
        // Padded rows: copy one at a time rather than assuming a stride.
        uint8_t* out = static_cast<uint8_t*>(pixels);
        for (int y = 0; y < frame.height; ++y) {
            std::memcpy(out + (size_t)y * pitch,
                        videoStaging_.data() + (size_t)y * stagingStride,
                        (size_t)stagingStride);
        }
    }
    SDL_UnlockTexture(target);
    videoTexture_ = target;
    const uint64_t unlockEnd = Platform::NowMs();

    statConvertMs_ += (double)(convertEnd - convertStart);
    statUploadMs_  += (double)(unlockEnd - convertEnd);
    ++statFrames_;

    logPlaybackStats();
    return true;
}

// Per frame, over the last couple of seconds, on the main thread.
void App::logPlaybackStats()
{
    // The console reopens the log for every line.
    if (!settings_.diagnostics) return;
    if (!player_ || statFrames_ <= 0) return;

    const uint64_t now = Platform::NowMs();
    if (statLastLogMs_ == 0) statLastLogMs_ = now;
    if (now - statLastLogMs_ < 2000) return;

    // A loop overrunning 16.7ms costs a whole vblank.
    const int loops = statLoops_ > 0 ? statLoops_ : 1;
    const int decMs = player_ ? player_->takeDecodeMs() : 0;
    const int decFr = player_ ? player_->takeDecodeFrames() : 0;
    LOGF("[player] %d frames in %lums: decode %s ms, convert %s ms, upload %s ms, "
         "queue %d, segments %d, decoded %d, dropped %d",
         statFrames_, (unsigned long)(now - statLastLogMs_),
         bj::ToString(decFr > 0 ? (double)decMs / decFr : 0.0, 1).c_str(),
         bj::ToString(statConvertMs_ / statFrames_, 1).c_str(),
         bj::ToString(statUploadMs_ / statFrames_, 1).c_str(),
         player_->queuedFrames(), player_->bufferedSegments(),
         player_->decodedFrames(), player_->droppedFrames());
    LOGF("[player] %d loops in %lums: draw %s ms, present %s ms",
         statLoops_, (unsigned long)(now - statLastLogMs_),
         bj::ToString(statDrawMs_ / loops, 1).c_str(),
         bj::ToString(statPresentSumMs_ / loops, 1).c_str());
    statFrames_ = 0;
    statLoops_  = 0;
    statConvertMs_ = statUploadMs_ = 0.0;
    statDrawMs_ = statPresentSumMs_ = 0.0;
    statLastLogMs_ = now;
}

void App::signOut()
{
    pool_.submit([this] {
        client_.signOut();
        pool_.post([this] {
            libraries_.clear();
            items_.clear();
            art_->clear();
            toast("Signed out");
            showServers();
        });
    });
}

// ---------------------------------------------------------------- pointer

// Or a row scrolled off the top keeps a tap target in the title bar.
void App::clipZones(const SDL_Rect* clip)
{
    zoneClipped_ = (clip != nullptr);
    if (clip) {
        zoneClip_ = *clip;
        SDL_RenderSetClipRect(sdl_, clip);
        return;
    }
    // Never null: the original Xbox backend only reprograms the scissor when
    // the rectangle itself changes, so clearing it that way leaves the last
    // one in force and everything after it draws into a box.
    const SDL_Rect whole = { 0, 0, logicalW_, logicalH_ };
    SDL_RenderSetClipRect(sdl_, &whole);
}

void App::pushZone(const HitZone& zone)
{
    if (!zoneClipped_) { zonesBuilding_.push_back(zone); return; }

    SDL_Rect visible;
    if (!SDL_IntersectRect(&zone.rect, &zoneClip_, &visible)) return;
    HitZone clipped = zone;
    clipped.rect = visible;
    zonesBuilding_.push_back(clipped);
}

void App::noteZone(const SDL_Rect& rect, Action action)
{
    HitZone zone;
    zone.rect   = rect;
    zone.kind   = HitZone::Kind::Action;
    zone.action = action;
    pushZone(zone);
}

void App::noteZone(const SDL_Rect& rect, HitZone::Kind kind, int index)
{
    HitZone zone;
    zone.rect  = rect;
    zone.kind  = kind;
    zone.index = index;
    pushZone(zone);
}

const HitZone* App::zoneAt(int x, int y) const
{
    for (const HitZone& zone : zones_) {
        if (x >= zone.rect.x && x < zone.rect.x + zone.rect.w &&
            y >= zone.rect.y && y < zone.rect.y + zone.rect.h) {
            return &zone;
        }
    }
    return nullptr;
}

void App::toLogical(int windowX, int windowY, int* outX, int* outY) const
{
    // Where a logical size is set, SDL has already mapped the event into
    // it, so SDL_RenderWindowToLogical would convert it a second time.
    int logicalW = 0, logicalH = 0;
    SDL_RenderGetLogicalSize(sdl_, &logicalW, &logicalH);
    if (logicalW > 0 && logicalH > 0) {
        *outX = windowX;
        *outY = windowY;
        return;
    }

    // Without one, the event carries window points while drawing happens in
    // output pixels, and on a high density display those are not the same.
    int winW = 0, winH = 0, outW = 0, outH = 0;
    SDL_GetWindowSize(window_, &winW, &winH);
    SDL_GetRendererOutputSize(sdl_, &outW, &outH);
    const int pixelX = winW > 0 ? windowX * outW / winW : windowX;
    const int pixelY = winH > 0 ? windowY * outH / winH : windowY;

    // A render scale, unlike a logical size, does not bring the event with
    // it: the drawing shrinks and the press stays where it landed.
    float scaleX = 1.0f, scaleY = 1.0f;
    SDL_RenderGetScale(sdl_, &scaleX, &scaleY);
    *outX = scaleX > 0.0f ? (int)((float)pixelX / scaleX + 0.5f) : pixelX;
    *outY = scaleY > 0.0f ? (int)((float)pixelY / scaleY + 0.5f) : pixelY;
}

namespace {

// Far enough that it was meant as a drag, not a tap that wandered.
constexpr int kDragSlopPx = 16;

}  // namespace

void App::scrollSidebarBy(float pixels)
{
    if (sidebar_.empty()) return;
    constexpr float kRowPitch = 62.0f;

    // The upper clamp lives in the draw, where the row count is known.
    sidebarDragPx_ += pixels;
    while (sidebarDragPx_ >= kRowPitch) {
        sidebarDragPx_ -= kRowPitch;
        ++sidebarScroll_;
    }
    while (sidebarDragPx_ <= -kRowPitch) {
        sidebarDragPx_ += kRowPitch;
        --sidebarScroll_;
    }
    if (sidebarScroll_ < 0) sidebarScroll_ = 0;
    focusAdrift_ = true;
}

// Whichever list the current screen scrolls.
void App::scrollBy(float pixels)
{
    const int bodyHeight = logicalH_ - kTopBarHeight - kHintBarHeight - 16;

    if (screen_ == Screen::Detail) {
        detailScrollPx_ += pixels;
        clampDetailScroll();
        return;
    }

    if (screen_ == Screen::Home) {
        int total = 0;
        for (size_t r = 0; r < homeRows_.size(); ++r) total += homeRowHeight(r);
        const float maxScroll =
            (float)(total > bodyHeight ? total - bodyHeight : 0);

        homeScrollTargetPx_ += pixels;
        if (homeScrollTargetPx_ > maxScroll) homeScrollTargetPx_ = maxScroll;
        if (homeScrollTargetPx_ < 0.0f)      homeScrollTargetPx_ = 0.0f;
        homeScrollPx_ = homeScrollTargetPx_;
        focusAdrift_ = true;
        return;
    }

    if (screen_ == Screen::Playing) {
        queueScrollPx_ += pixels;
        if (queueScrollPx_ < 0.0f) queueScrollPx_ = 0.0f;
        return;
    }

    if (screen_ == Screen::Profile) {
        if (picker_ != PickerFor::None) {
            pickerScrollPx_ += pixels;
            if (pickerScrollPx_ > pickerMaxScrollPx_) {
                pickerScrollPx_ = pickerMaxScrollPx_;
            }
            if (pickerScrollPx_ < 0.0f) pickerScrollPx_ = 0.0f;
            return;
        }
        profileScrollPx_ += pixels;
        if (profileScrollPx_ > profileMaxScrollPx_) {
            profileScrollPx_ = profileMaxScrollPx_;
        }
        if (profileScrollPx_ < 0.0f) profileScrollPx_ = 0.0f;
        return;
    }

    if (screen_ == Screen::Servers) {
        if (sheet_ != ServerSheet::None) {
            sheetScrollPx_ += pixels;
            if (sheetScrollPx_ > sheetMaxScrollPx_) {
                sheetScrollPx_ = sheetMaxScrollPx_;
            }
            if (sheetScrollPx_ < 0.0f) sheetScrollPx_ = 0.0f;
            return;
        }
        serversScrollPx_ += pixels;
        if (serversScrollPx_ > serversMaxScrollPx_) {
            serversScrollPx_ = serversMaxScrollPx_;
        }
        if (serversScrollPx_ < 0.0f) serversScrollPx_ = 0.0f;
        focusAdrift_ = true;
        return;
    }

    if (screen_ == Screen::Settings) {
        // From the last frame: one row wraps, so the height is not known
        // until it has been laid out once.
        settingsScrollPx_ += pixels;
        if (settingsScrollPx_ > settingsMaxScrollPx_) {
            settingsScrollPx_ = settingsMaxScrollPx_;
        }
        if (settingsScrollPx_ < 0.0f) settingsScrollPx_ = 0.0f;
        focusAdrift_ = true;
        return;
    }

    if (screen_ == Screen::Browse && onSearchScreen()) {
        searchScrollPx_ += pixels;
        if (searchScrollPx_ > searchMaxScrollPx_) {
            searchScrollPx_ = searchMaxScrollPx_;
        }
        if (searchScrollPx_ < 0.0f) searchScrollPx_ = 0.0f;
        return;
    }

    if (screen_ != Screen::Browse || items_.empty()) return;

    if (curKind_ == LevelKind::Tracks) {
        const int listBody = logicalH_ - kTopBarHeight - 24 - kHintBarHeight - 12;
        const int header   = drilledIn() ? trackHeaderHeight() : 0;
        const float maxScroll = (float)std::max(
            0, header + (int)items_.size() * kTrackRowHeight - listBody);

        gridScrollTargetPx_ += pixels;
        if (gridScrollTargetPx_ > maxScroll) gridScrollTargetPx_ = maxScroll;
        if (gridScrollTargetPx_ < 0.0f)      gridScrollTargetPx_ = 0.0f;
        gridScrollPx_ = gridScrollTargetPx_;
        focusAdrift_ = true;
        maybeLoadMore();
        return;
    }

    const GridMetrics g = gridMetrics();
    const int rowStride = g.tileHeight + g.gapY;
    if (rowStride <= 0) return;
    const int totalRows = ((int)items_.size() + g.columns - 1) / g.columns;
    const int gridBody  = logicalH_ - g.originY - kHintBarHeight - 8;
    const float maxScroll =
        std::max(0.0f, (float)(totalRows * rowStride - gridBody));

    gridScrollTargetPx_ += pixels;
    if (gridScrollTargetPx_ > maxScroll) gridScrollTargetPx_ = maxScroll;
    if (gridScrollTargetPx_ < 0.0f)      gridScrollTargetPx_ = 0.0f;
    // No easing: a list that lags behind a finger feels broken.
    gridScrollPx_ = gridScrollTargetPx_;
    focusAdrift_ = true;
    maybeLoadMore();
}

void App::realignFocus()
{
    focusAdrift_ = false;

    if (!sidebar_.empty() && sidebarVisibleRows_ > 0) {
        const int last = std::min(sidebarScroll_ + sidebarVisibleRows_ - 1,
                                  (int)sidebar_.size() - 1);
        if (libraryIndex_ < sidebarScroll_) libraryIndex_ = sidebarScroll_;
        if (libraryIndex_ > last)           libraryIndex_ = last;
    }

    if (screen_ == Screen::Home) {
        int top = 0;
        for (size_t r = 0; r < homeRows_.size(); ++r) {
            const int height = homeRowHeight(r);
            if ((float)(top + height) > homeScrollPx_) {
                homeRow_ = (int)r;
                break;
            }
            top += height;
        }
        return;
    }

    if (screen_ == Screen::Servers) {
        const std::vector<ServerRow> rows = serverRows();
        const size_t count = std::min(serversRowTop_.size(), rows.size());
        for (size_t i = 0; i < count; ++i) {
            if (rows[i].kind == ServerRow::Kind::Heading) continue;
            const float bottom =
                (float)(serversRowTop_[i] + serversRowHeight_[i]);
            if (bottom > serversScrollPx_) { serversRow_ = (int)i; break; }
        }
        return;
    }

    if (screen_ == Screen::Settings) {
        const std::vector<SettingsEntry> rows = settingsRows();
        const size_t count = std::min(settingsRowTop_.size(), rows.size());
        for (size_t i = 0; i < count; ++i) {
            if (rows[i].action == SettingAction::Heading) continue;
            if (rows[i].action == SettingAction::DiagnosticsNote) continue;
            const float bottom =
                (float)(settingsRowTop_[i] + settingsRowHeight_[i]);
            if (bottom > settingsScrollPx_) { settingsRow_ = (int)i; break; }
        }
        return;
    }

    if (screen_ != Screen::Browse || items_.empty()) return;

    if (curKind_ == LevelKind::Tracks) {
        const int header = drilledIn() ? trackHeaderHeight() : 0;
        const int row = ((int)gridScrollPx_ - header + kTrackRowHeight - 1)
                        / kTrackRowHeight;
        itemIndex_ = std::min(std::max(row, 0), (int)items_.size() - 1);
        return;
    }

    const GridMetrics g = gridMetrics();
    const int rowStride = g.tileHeight + g.gapY;
    if (rowStride <= 0) return;
    const int row = (int)(gridScrollPx_ / rowStride);
    // Keeps the column, so moving up and down a grid does not wander sideways.
    const int index = row * g.columns + (itemIndex_ % g.columns);
    itemIndex_ = std::min(index, (int)items_.size() - 1);
}

void App::showSettings(Screen from)
{
    // Or the last screen's field draws over this one.
    if (textEntryOpen()) cancelTextEntry();
    settingsFrom_     = from;
    screen_           = Screen::Settings;
    settingsPage_     = SettingsPage::Main;
    settingsRow_      = 0;
    settingsScrollPx_ = 0.0f;
    focusAdrift_      = false;
    sidebarFocused_   = false;
    bottomBarFocused_ = false;
    drawerOpen_       = false;
}

void App::revealSettingsRow()
{
    if (settingsRow_ < 0) return;
    if ((size_t)settingsRow_ >= settingsRowTop_.size()) return;
    if (settingsViewHeight_ <= 0) return;

    const float top    = (float)settingsRowTop_[(size_t)settingsRow_];
    const float bottom = top + (float)settingsRowHeight_[(size_t)settingsRow_];

    if (top < settingsScrollPx_) settingsScrollPx_ = top;
    if (bottom > settingsScrollPx_ + (float)settingsViewHeight_) {
        settingsScrollPx_ = bottom - (float)settingsViewHeight_;
    }
    if (settingsScrollPx_ > settingsMaxScrollPx_) {
        settingsScrollPx_ = settingsMaxScrollPx_;
    }
    if (settingsScrollPx_ < 0.0f) settingsScrollPx_ = 0.0f;
}

bool App::handlePointer(const SDL_Event& event)
{
    if (event.type == SDL_MOUSEWHEEL) {
        // A trackpad sends fractions, and a slow sideways swipe rounds to
        // zero on the integer fields. Precise values arrived in SDL 2.0.18;
        // no console here has a trackpad, so the old path is fine for them.
#if SDL_VERSION_ATLEAST(2, 0, 18)
        float wheelX = event.wheel.preciseX;
        float wheelY = event.wheel.preciseY;
#else
        float wheelX = (float)event.wheel.x;
        float wheelY = (float)event.wheel.y;
#endif
        if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
            wheelX = -wheelX;
            wheelY = -wheelY;
        }

        // Sideways over a row moves the row; everything else moves the page.
        if (std::abs(wheelX) > std::abs(wheelY)) {
            int windowX = 0, windowY = 0;
            SDL_GetMouseState(&windowX, &windowY);
            int x = 0, y = 0;
            toLogical(windowX, windowY, &x, &y);
            const int key = shelfAt(x, y);
            if (key >= 0) {
                Shelf& shelf = shelves_[key];
                shelf.offset -= wheelX * 40.0f;
                if (shelf.offset < 0.0f) shelf.offset = 0.0f;
                if (shelf.offset > shelf.maxOffset) shelf.offset = shelf.maxOffset;
                shelf.velocity = 0.0f;
                return true;
            }
        }
        scrollBy(-wheelY * 80.0f);
        return true;
    }

    if (event.type == SDL_MOUSEBUTTONDOWN) {
        if (event.button.button != SDL_BUTTON_LEFT) return false;
        toLogical(event.button.x, event.button.y, &pointerX_, &pointerY_);
        pointerLastX_  = pointerX_;
        pointerLastY_  = pointerY_;
        pointerDown_   = true;
        pointerDrag_   = false;
        pointerDownMs_ = Platform::NowMs();

        const HitZone* zone = zoneAt(pointerX_, pointerY_);
        pressed_ = (zone != nullptr);
        if (pressed_) pressedRect_ = zone->rect;
        pointerOnSeek_ = zone && zone->kind == HitZone::Kind::Seek;
        if (pointerOnSeek_) pointerSeekBar_ = zone->rect;

        // Above the fixed bar, or a drag fights the service tabs.
        pointerOnSidebar_ =
            (sidebarDocked_ || drawerOpen_) &&
            pointerX_ < sidebarX_ + sidebarWidth_ && pointerY_ > kTopBarHeight &&
            pointerY_ < logicalH_ - kHintBarHeight - kBottomBarHeight;

#if BJ_HANDHELD
        // The left edge belongs to the system's Back gesture. The drawer has
        // its own button, so nothing here fights for that strip.
        edgeSwipe_ = false;
#else
        edgeSwipe_ = !sidebarDocked_ && !drawerOpen_ &&
                     pointerX_ < kEdgeSwipePx && pointerY_ > kTopBarHeight;
#endif

        pointerShelf_ = drawerOpen_ ? -1 : shelfAt(pointerX_, pointerY_);
        if (pointerShelf_ >= 0) shelves_[pointerShelf_].velocity = 0.0f;
        sidebarDragPx_ = 0.0f;
        return true;
    }

    if (event.type == SDL_MOUSEMOTION) {
        if (!pointerDown_) return false;
        int x = 0, y = 0;
        toLogical(event.motion.x, event.motion.y, &x, &y);

        const int movedX = x - pointerX_;
        const int movedY = y - pointerY_;
        if (!pointerDrag_ &&
            (movedX * movedX + movedY * movedY) > kDragSlopPx * kDragSlopPx) {
            pointerDrag_ = true;
            // Settled once, so a wandering thumb cannot change it midway.
            pointerAxis_ = (std::abs(movedX) > std::abs(movedY))
                         ? DragAxis::Horizontal : DragAxis::Vertical;
        }
        // The content follows the finger, so dragging up scrolls down.
        if (pointerDrag_) {
            // Once it is a drag it is no longer a press on anything.
            pressed_ = false;
            if (pointerAxis_ == DragAxis::Horizontal && pointerShelf_ >= 0 &&
                !edgeSwipe_) {
                Shelf& shelf = shelves_[pointerShelf_];
                const float moved = (float)(pointerLastX_ - x);
                shelf.offset += moved;
                if (shelf.offset < 0.0f) shelf.offset = 0.0f;
                if (shelf.offset > shelf.maxOffset) shelf.offset = shelf.maxOffset;
                shelf.velocity = moved;
            } else if (pointerAxis_ == DragAxis::Horizontal && edgeSwipe_) {
                float at = (float)x;
                if (at < 0.0f) at = 0.0f;
                if (at > (float)sidebarWidth_) at = (float)sidebarWidth_;
                drawerPx_ = at;
            } else if (pointerAxis_ == DragAxis::Vertical) {
                if (pointerOnSidebar_) scrollSidebarBy((float)(pointerLastY_ - y));
                else                   scrollBy((float)(pointerLastY_ - y));
            }
        }
        pointerLastX_ = x;
        pointerLastY_ = y;
        return true;
    }

    if (event.type == SDL_MOUSEBUTTONUP) {
        if (event.button.button != SDL_BUTTON_LEFT) return false;
        const bool wasDrag = pointerDrag_;
        const DragAxis axis = pointerAxis_;
        pointerDown_      = false;
        pointerDrag_      = false;
        pointerOnSidebar_ = false;
        pressed_          = false;
        pointerAxis_      = DragAxis::Unknown;

        int x = 0, y = 0;
        toLogical(event.button.x, event.button.y, &x, &y);

        if (edgeSwipe_) {
            edgeSwipe_ = false;
            if (wasDrag && axis == DragAxis::Horizontal) {
                drawerOpen_ = drawerPx_ > (float)sidebarWidth_ / 3.0f;
                return true;
            }
        }

        // Pushed back the way it came.
        if (drawerOpen_ && wasDrag && axis == DragAxis::Horizontal &&
            x - pointerX_ < -60) {
            drawerOpen_ = false;
            return true;
        }

        if (pointerShelf_ >= 0 && wasDrag && axis == DragAxis::Horizontal) {
            pointerShelf_ = -1;
            return true;
        }
        pointerShelf_ = -1;

        if (wasDrag && axis == DragAxis::Horizontal &&
            screen_ == Screen::Playing && player_ && player_->audioOnly()) {
            // The same gate the stick and the hint bar use: a panel with
            // nothing in it is not somewhere to swipe to.
            const int moved = x - pointerX_;
            if (moved < -60 && !lyrics_.empty()) {
                nowPlayingPanel_ = NowPlayingPanel::Lyrics;
            }
            if (moved > 60 && queue_.size() > 1) {
                nowPlayingPanel_ = NowPlayingPanel::Queue;
            }
            return true;
        }

        if (pointerOnSeek_) {
            pointerOnSeek_ = false;
            pointerLastX_  = x;
            HitZone seek;
            seek.rect = pointerSeekBar_;
            seek.kind = HitZone::Kind::Seek;
            tapZone(seek);
            return true;
        }
        if (wasDrag) return true;
        // Not on a console: a Wii U GamePad is a touch screen with buttons
        // round it, and nothing switches back once a tap has switched it.
        if (!kFixedInputScheme) useInputScheme(InputScheme::Touch);
        if (const HitZone* zone = zoneAt(x, y)) {
            tapZone(*zone);
            return true;
        }

        // A mis-tap in a gutter should not navigate.
        if (screen_ != Screen::Playing || !player_) return true;

        // The middle is left alone, so the first tap of a jump is not
        // also a pause.
        constexpr uint64_t kDoubleTapMs = 400;
        const uint64_t now  = Platform::NowMs();
        const int      edge = logicalW_ / 3;
        const int      side = (x < edge) ? -1 : (x > logicalW_ - edge) ? 1 : 0;
        const bool doubled = side != 0 && side == lastTapSide_ &&
                             now - lastTapMs_ < kDoubleTapMs;
        lastTapMs_   = now;
        lastTapSide_ = doubled ? 0 : side;   // a third tap starts over

        if (doubled) {
            if (player_->audioOnly()) {
                player_->seekAudio(player_->positionSeconds() + side * 10);
            } else {
                seekBy(side * 10);
            }
            seekFlashSide_    = side;
            seekFlashUntilMs_ = now + 600;
            controlsUntilMs_  = now + 4000;
            return true;
        }

        const bool showing = player_->paused() || now < controlsUntilMs_;
        if (showing && side == 0) handleAction(Action::Accept);
        else                      controlsUntilMs_ = now + 4000;
        return true;
    }

    return false;
}

// Moves the focus, then does what Accept would, so nothing below has to
// know about touch.
void App::tapZone(const HitZone& zone)
{
    focusAdrift_ = false;

    switch (zone.kind) {
        case HitZone::Kind::Action:
            handleAction(zone.action);
            return;

        case HitZone::Kind::Tile:
            sidebarFocused_   = false;
            bottomBarFocused_ = false;
            if (zone.index < (int)items_.size()) itemIndex_ = zone.index;
            handleAction(Action::Accept);
            return;

        case HitZone::Kind::SearchTile: {
            const int row = zone.index / 1000;
            const int col = zone.index % 1000;
            if (row >= (int)searchRows_.size()) return;
            sidebarFocused_   = false;
            bottomBarFocused_ = false;
            searchOnField_ = false;
            searchRow_     = row;
            searchRows_[(size_t)row].focus = col;
            handleSearchAction(Action::Accept);
            return;
        }

        case HitZone::Kind::HomeTile: {
            const int row = zone.index / 1000;
            const int col = zone.index % 1000;
            if (row >= (int)homeRows_.size()) return;
            sidebarFocused_   = false;
            bottomBarFocused_ = false;
            homeRow_ = row;
            homeRows_[(size_t)row].focus = col;
            handleAction(Action::Accept);
            return;
        }

        case HitZone::Kind::Menu:
            drawerOpen_ = !drawerOpen_;
            return;

        case HitZone::Kind::TextField:
            if (textEntryOpen()) {
                // Dismissed by the device's own gesture. Bring it back.
                SDL_StartTextInput();
                return;
            }
            // Nothing was being typed into, so the tap is asking to start.
            if (screen_ == Screen::Browse && onSearchScreen()) {
                beginTextEntry(KeyboardFor::Search, searchAsked_);
            } else {
                beginTextEntry(keyboardFor_, searchTerm_);
            }
            return;

        case HitZone::Kind::TextDone:
            commitTextEntry();
            return;

        case HitZone::Kind::TextCancel:
            cancelTextEntry();
            return;

        case HitZone::Kind::SheetRow: {
            // A swatch carries its own choice in the low digits.
            const std::vector<SheetRow> rows = sheetRows();
            const int at     = zone.index / 100;
            const int choice = zone.index % 100;
            if (at < 0 || at >= (int)rows.size()) return;
            sheetRow_ = at;
            if (rows[(size_t)at].kind == SheetRow::Kind::EditFace) {
                editProfile_.face = choice;
                return;
            }
            if (rows[(size_t)at].kind == SheetRow::Kind::EditTint) {
                editProfile_.tint = choice;
                return;
            }
            activateSheetRow(rows[(size_t)at]);
            return;
        }

        case HitZone::Kind::DetailDeed: {
            DetailDeed deeds[kMaxDetailDeeds];
            const int count = detailDeeds(deeds);
            if (zone.index < 0 || zone.index >= count) return;
            detailSimilarFocus_ = -1;
            detailActionFocus_  = zone.index;
            activateDetailDeed(deeds[zone.index]);
            return;
        }

        case HitZone::Kind::Trailer:
#if BJ_HAS_BROWSER
            // Handed to the system, which knows what a YouTube link is and
            // we do not. Guarded rather than merely unreachable: the 360's
            // SDL does not export SDL_OpenURL at all, so naming it here is
            // a link error even on a path nothing can take.
            if (!detailItem_.trailerUrl.empty() &&
                SDL_OpenURL(detailItem_.trailerUrl.c_str()) != 0) {
                toast("Nothing here can open that link");
            }
#endif
            return;

        case HitZone::Kind::SimilarTile:
            if (zone.index >= 0 && zone.index < (int)detailSimilar_.size()) {
                const JfItem next = detailSimilar_[(size_t)zone.index];
                detailStack_.push_back(detailItem_);
                openDetailItem(next);
            }
            return;

        case HitZone::Kind::WatchOn: {
#if BJ_HAS_SERVICES && BJ_HAS_BROWSER
            if (zone.index < 0 ||
                zone.index >= (int)detailWatch_.offers.size()) {
                return;
            }
            const WatchOffer& offer = detailWatch_.offers[(size_t)zone.index];

            // Nothing in the URL comes from the availability data.
            // Unknown services fall back to the JustWatch page, which is
            // the link their terms want used.
            std::string where = ServiceSearchUrl(offer.provider,
                                                 detailItem_.name);
            if (where.empty()) where = detailWatch_.link;
            if (where.empty()) {
                toast("No way through to " + offer.provider.name);
                return;
            }
            if (SDL_OpenURL(where.c_str()) != 0) {
                toast("Nothing here can open that");
            }
#endif
            return;
        }

        case HitZone::Kind::LookUp: {
#if BJ_HAS_BROWSER
            if (detailItem_.tmdbId.empty()) return;
            const std::string kind =
                (detailItem_.type == "Series") ? "tv" : "movie";
            const std::string where = "https://www.themoviedb.org/" + kind +
                                      "/" + detailItem_.tmdbId;
            if (SDL_OpenURL(where.c_str()) != 0) {
                toast("Nothing here can open that");
            }
#endif
            return;
        }

        case HitZone::Kind::Account:
            showProfile(screen_);
            return;

        case HitZone::Kind::ProfileRow:
            profileRow_ = zone.index;
            handleProfileAction(Action::Accept);
            return;

        case HitZone::Kind::PickerRow:
            if (zone.index < 0) {
                pickerAll_ = true;
                return;
            }
            pickerRow_ = zone.index;
            handlePickerAction(Action::Accept);
            return;

        case HitZone::Kind::EditServer:
            openEditSheet(zone.index);
            return;

        case HitZone::Kind::MiniPlayer:
            if (!player_ || !player_->audioOnly()) return;
            drawerOpen_ = false;
            screen_     = Screen::Playing;
            return;

        case HitZone::Kind::MiniToggle:
            if (!player_) return;
            player_->setPaused(!player_->paused());
            return;

        case HitZone::Kind::Scrim:
            drawerOpen_ = false;
            return;

        case HitZone::Kind::Sidebar:
            bottomBarFocused_ = false;
            // A shut drawer leaves nothing for focus to sit on.
            sidebarFocused_   = sidebarDocked_;
            // Picking somewhere to go is also finishing with the drawer.
            drawerOpen_ = false;
            openSidebarEntry(zone.index);
            return;

        case HitZone::Kind::Service:
            // These live inside the drawer, so choosing one finishes
            // with it.
            drawerOpen_       = false;
            sidebarFocused_   = false;
            bottomBarFocused_ = true;
            // Negative is the server row, which sits above the tabs.
            if (zone.index < 0) {
                bottomRow_ = 0;
            } else {
                bottomRow_ = 1;
                bottomTab_ = zone.index;
            }
            handleServiceTabs(Action::Accept);
            return;

        case HitZone::Kind::SettingRow:
            sidebarFocused_   = false;
            bottomBarFocused_ = false;
            settingsRow_ = zone.index;
            handleAction(Action::Accept);
            return;

        case HitZone::Kind::MenuRow:
            // Only one menu is ever open, and each keeps its own row.
            if (playerMenuOpen_) playerMenuRow_ = zone.index;
            else                 browseMenuRow_ = zone.index;
            handleAction(Action::Accept);
            return;

        case HitZone::Kind::ServerRow:
            serversRow_ = zone.index;
            handleServersAction(Action::Accept);
            return;

        case HitZone::Kind::QueueRow:
            if (zone.index >= 0 && zone.index < (int)queue_.size()) {
                queuePos_ = zone.index;
                startPlayback(queue_[(size_t)queueOrder_[(size_t)queuePos_]],
                              true);
            }
            return;

        case HitZone::Kind::MusicTab:
            sidebarFocused_   = false;
            bottomBarFocused_ = false;
            musicSection_ = zone.index;
            navStack_.clear();
            drill_ = false;
            loadMusicSection(musicSection_, musicLibraryId_);
            return;

        case HitZone::Kind::Key:
            keyRow_ = zone.index / 100;
            keyCol_ = zone.index % 100;
            handleAction(Action::Accept);
            return;

        case HitZone::Kind::Seek: {
            const double duration = playingItem_.runtimeSeconds();
            if (!player_ || duration <= 0.0 || zone.rect.w <= 0) return;
            float across = (float)(pointerLastX_ - zone.rect.x) /
                           (float)zone.rect.w;
            if (across < 0.0f) across = 0.0f;
            if (across > 1.0f) across = 1.0f;

            if (player_->audioOnly()) {
                player_->seekAudio(across * duration);
                return;
            }
            const double now = player_->startOffsetSeconds() +
                               player_->positionSeconds();
            seekBy((int)(across * duration - now));
            return;
        }
    }
}

// ----------------------------------------------------------------- input

Action App::translate(const SDL_Event& event) const
{
    if (event.type == SDL_QUIT) return Action::Quit;

    if (event.type == SDL_KEYDOWN) {
        switch (event.key.keysym.sym) {
            case SDLK_UP:     case SDLK_w: return Action::Up;
            case SDLK_DOWN:   case SDLK_s: return Action::Down;
            case SDLK_LEFT:   case SDLK_a: return Action::Left;
            case SDLK_RIGHT:  case SDLK_d: return Action::Right;
            // SELECT and KP_ENTER are what a TV remote's centre button and a
            // numeric keypad send.
            case SDLK_RETURN: case SDLK_KP_ENTER:
            case SDLK_SELECT: case SDLK_SPACE: return Action::Accept;
            // AC_BACK is Android's own back gesture and the TV remote's.
            case SDLK_ESCAPE: case SDLK_BACKSPACE:
            case SDLK_AC_BACK: return Action::Back;
            case SDLK_TAB:    return Action::Menu;
            case SDLK_r:      return Action::Refresh;
            case SDLK_x:      return Action::Options;
            case SDLK_PAGEUP:   return Action::PageUp;
            case SDLK_PAGEDOWN: return Action::PageDown;
            case SDLK_F1:     return Action::None;   // handled below as debug
            default: return Action::None;
        }
    }

    if (event.type == SDL_CONTROLLERBUTTONDOWN) {
        switch (event.cbutton.button) {
            // Directions are handled by the repeat pump, not here.
            case SDL_CONTROLLER_BUTTON_DPAD_UP:
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return Action::None;
            // USE_BUTTON_LABELS is set, so BUTTON_A is the button labeled
            // A rather than the one in the Xbox A position.
            case SDL_CONTROLLER_BUTTON_A:          return Action::Accept;
            case SDL_CONTROLLER_BUTTON_B:          return Action::Back;
            case SDL_CONTROLLER_BUTTON_Y:          return Action::Refresh;
            case SDL_CONTROLLER_BUTTON_X:          return Action::Options;
            case SDL_CONTROLLER_BUTTON_START:      return Action::Menu;
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return Action::PageUp;
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return Action::PageDown;
            default: return Action::None;
        }
    }

    return Action::None;
}

void App::openController(int deviceIndex)
{
    if (!SDL_IsGameController(deviceIndex)) {
        LOGV("[input] %d: \"%s\" has no mapping, ignoring",
             deviceIndex, SDL_JoystickNameForIndex(deviceIndex));
        return;
    }
    SDL_GameController* pad = SDL_GameControllerOpen(deviceIndex);
    if (!pad) return;
    controllers_.push_back(pad);
    LOGF("[input] %s connected", SDL_GameControllerName(pad));
}

void App::closeController(SDL_JoystickID which)
{
    for (auto it = controllers_.begin(); it != controllers_.end(); ++it) {
        SDL_Joystick* joystick = SDL_GameControllerGetJoystick(*it);
        if (joystick && SDL_JoystickInstanceID(joystick) == which) {
            LOGF("[input] %s disconnected", SDL_GameControllerName(*it));
            SDL_GameControllerClose(*it);
            controllers_.erase(it);
            return;
        }
    }
}

// Once immediately, then repeating after a pause.
void App::pumpHeldDirection()
{
    const Action current = (stickDirection_ != Action::None) ? stickDirection_
                                                             : dpadDirection_;

    if (current == Action::None) {
        heldDirection_ = Action::None;
        return;
    }

    const uint64_t now = Platform::NowMs();
    if (current != heldDirection_) {
        heldDirection_    = current;
        heldNextRepeatMs_ = now + 420;   // pause before repeating
        handleAction(current);
        return;
    }

    if (now >= heldNextRepeatMs_) {
        heldNextRepeatMs_ = now + 110;   // then briskly
        handleAction(current);
    }
}

// Only the handheld build asks: only there does back mean leave.
bool App::atRootScreen() const
{
    if (drawerOpen_ || textEntryOpen()) return false;
    switch (screen_) {
        case Screen::Servers:
            // A panel over the list is a step to unwind first.
            return sheet_ == ServerSheet::None;
        case Screen::Connecting:
            return true;
#if BJ_HANDHELD
        // Home is the only root on a phone: Back from a library goes there
        // rather than quitting from halfway in.
        case Screen::Home:
            return true;
        case Screen::Browse:
            return false;
#else
        case Screen::Home:
            // The sidebar is the last stop before the door.
            return sidebarFocused_;
        case Screen::Browse:
            return !drilledIn() && sidebarFocused_ && !browseMenuOpen_;
#endif
        default:
            return false;
    }
}

void App::handleAction(Action action)
{
#if BJ_HANDHELD
    const bool wasSidebar = sidebarFocused_;
    // Back is how anything is left on a phone, never the sidebar's to keep.
    // Let go of it first so the page underneath unwinds itself.
    if (action == Action::Back && sidebarFocused_ && !drawerOpen_) {
        sidebarFocused_ = false;
    }
    dispatchAction(action);
    settleSidebarFocus(action, wasSidebar);
#else
    dispatchAction(action);
#endif
}

#if BJ_HANDHELD
void App::settleSidebarFocus(Action action, bool wasSidebar)
{
    // The pages that send focus to the sidebar on Back mean "up a level",
    // and up from anything on a phone is Home.
    const bool justTaken = sidebarFocused_ && !wasSidebar;
    if (justTaken && action == Action::Back) {
        backToHome();
        return;
    }
    if (sidebarDocked_) return;

    // Leaving the drawer by pad puts it away.
    if (wasSidebar && !sidebarFocused_) { drawerOpen_ = false; return; }
    // Left off the edge of a page: show where focus went.
    if (justTaken && !drawerOpen_) { drawerOpen_ = true; return; }
    // Shut some other way, so the focus goes with it.
    if (sidebarFocused_ && !drawerOpen_) sidebarFocused_ = false;
}

void App::backToHome()
{
    sidebarFocused_ = false;
    drawerOpen_     = false;
    if (showingSeerr_) {
        switchSource(MediaSource::Jellyfin);
        sidebarFocused_ = false;
        return;
    }
    for (size_t i = 0; i < sidebar_.size(); ++i) {
        if (sidebar_[i].kind == SidebarEntry::Kind::Home) {
            libraryIndex_ = (int)i;
            break;
        }
    }
    musicOpen_ = false;
    screen_    = Screen::Home;
    if (homeRows_.empty() && !homeLoading_) loadHome();
}
#endif

void App::dispatchAction(Action action)
{
    if (action == Action::Quit) { running_ = false; return; }
    if (action == Action::None) return;
    lastInputMs_ = Platform::NowMs();

    // Back unwinds whatever is on top before it unwinds the page: the drawer
    // first, then anything being typed into, then the screen itself.
    if (action == Action::Back && drawerOpen_) {
        drawerOpen_ = false;
        return;
    }

    // A raised keyboard owns the buttons, whatever screen raised it. Left
    // to each screen, the ones that ask for a server address get missed.
    if (keyboardOpen_) { handleKeyboardAction(action); return; }

    // The device's own keyboard has no row of buttons for this, so back
    // means put the field away rather than leave the page under it.
    if (typingDirect_ && action == Action::Back) { cancelTextEntry(); return; }

    // A drag left the focus off screen. Carry on from what is visible
    // rather than hauling the list back.
    if (focusAdrift_) {
        switch (action) {
            case Action::Up:
            case Action::Down:
            case Action::Left:
            case Action::Right:
            case Action::PageUp:
            case Action::PageDown:
                realignFocus();
                break;
            default:
                break;
        }
    }

#if BJ_HANDHELD
    // Back is trapped, so the only way out has to be named here.
    if (action == Action::Back && atRootScreen()) {
        running_ = false;
        return;
    }
#endif

    switch (screen_) {
        case Screen::Connecting:
            if (action == Action::Accept && !errorLine_.empty()) startup();
            break;
        case Screen::Servers:      handleServersAction(action); break;
        case Screen::Home:     handleHomeAction(action); break;
        case Screen::Settings: handleSettingsAction(action); break;
        case Screen::Profile:  handleProfileAction(action);  break;
        case Screen::About:
            if (action == Action::Back || action == Action::Accept) {
                screen_ = Screen::Settings;
            }
            break;
        case Screen::Browse:   handleBrowseAction(action); break;
        case Screen::Detail: handleDetailAction(action); break;
        case Screen::Playing:
            if (player_ && player_->audioOnly()) handleNowPlayingAction(action);
            else                                 handlePlayerAction(action);
            break;
    }
}

// Settings rows, in the order they are drawn.
namespace {
#if defined(__WIIU__)
  #define BJ_HAS_SECOND_SCREEN 1
#else
  #define BJ_HAS_SECOND_SCREEN 0
#endif


// 0 is direct: the server sends what it has, with no re-encode.
std::string QualityLabel(int height)
{
    if (height <= 0) return "Direct";
    return bj::ToString(height) + "p";
}

const char* DisplayLabel(Settings::Display display)
{
    switch (display) {
        case Settings::Display::TvOnly:      return "TV only";
        case Settings::Display::GamepadOnly: return "GamePad only";
        default:                             return "TV and GamePad";
    }
}
}  // namespace

void App::switchServer()
{
    // Released, not signed out: the token stays on disk under this server.
    pool_.submit([this] {
        client_.releaseSession();
        pool_.post([this] {
            libraries_.clear();
            sidebar_.clear();
            items_.clear();
            homeRows_.clear();
            art_->clear();
            showServers();
        });
    });
}

// `canLeave` is false where there is nothing to the right. True when the
// action was the sidebar's.
bool App::handleSidebarNav(Action action, bool canLeave)
{
    if (!sidebarFocused_) return false;

    switch (action) {
        case Action::Up:
            if (libraryIndex_ > 0) openSidebarEntry(libraryIndex_ - 1);
            return true;
        case Action::Down:
            if (libraryIndex_ + 1 < (int)sidebar_.size())
                openSidebarEntry(libraryIndex_ + 1);
            return true;
        case Action::Accept:
            // Search takes a query rather than handing focus to a grid.
            if (libraryIndex_ < (int)sidebar_.size() &&
                sidebar_[libraryIndex_].kind == SidebarEntry::Kind::Search) {
                beginSearch();
                return true;
            }
            if (canLeave) sidebarFocused_ = false;
            return true;
        case Action::Right:
            if (canLeave) sidebarFocused_ = false;
            return true;
        default:
            return true;   // the sidebar swallows the rest while focused
    }
}

bool App::handleServiceTabs(Action action)
{
    // Falling off the bottom of the sidebar lands on the bar.
    if (sidebarFocused_ && !bottomBarFocused_ && action == Action::Down &&
        libraryIndex_ + 1 >= (int)sidebar_.size()) {
        bottomBarFocused_ = true;
        bottomRow_ = 0;   // the server row is the first thing below the list
        // Start on the tab that is already in use.
        bottomTab_ = 0;
        return true;
    }

    if (!bottomBarFocused_) return false;

    const int lastTab = kServiceTabCount;   // the gear
    switch (action) {
        case Action::Left:
            if (bottomRow_ == 1 && bottomTab_ > 0) --bottomTab_;
            return true;
        case Action::Right:
            if (bottomRow_ == 1 && bottomTab_ < lastTab) ++bottomTab_;
            return true;
        case Action::Down:
            if (bottomRow_ == 0) bottomRow_ = 1;
            return true;
        case Action::Up:
            // Server row sits above the tabs; above that is the list again.
            if (bottomRow_ == 1) { bottomRow_ = 0; return true; }
            bottomBarFocused_ = false;
            sidebarFocused_   = true;
            return true;
        case Action::Back:
            bottomBarFocused_ = false;
            sidebarFocused_   = true;
            return true;
        case Action::Accept:
            if (bottomRow_ == 0) {
                bottomBarFocused_ = false;
                switchServer();
            } else if (bottomTab_ == lastTab) {
                bottomBarFocused_ = false;
                sidebarFocused_   = false;
                showSettings(Screen::Home);
            } else {
                switchSource(kServiceTabs[bottomTab_].source);
            }
            return true;
        default:
            return true;   // the bar swallows the rest while it has focus
    }
}

void App::handleSettingsAction(Action action)
{
    if (sheet_ != ServerSheet::None) { handleSheetAction(action); return; }

    if (!seerrCode_.empty() && action == Action::Back) {
        seerrCode_.clear();
        seerr_.quickConnectCancel();
        return;
    }
    if (client_.signedIn()) {
        if (handleServiceTabs(action)) return;
        if (handleSidebarNav(action, true)) return;
    }

    const std::vector<SettingsEntry> rows = settingsRows();
    const int count = (int)rows.size();
    if (settingsRow_ >= count) settingsRow_ = count - 1;

    if (settingsRow_ < count &&
        rows[(size_t)settingsRow_].action == SettingAction::Heading) {
        settingsRow_ = nextSettingsRow(rows, settingsRow_, 1);
    }

    switch (action) {
        case Action::Up:
            settingsRow_ = nextSettingsRow(rows, settingsRow_, -1);
            revealSettingsRow();
            return;
        case Action::Down:
            settingsRow_ = nextSettingsRow(rows, settingsRow_, 1);
            revealSettingsRow();
            return;
        case Action::Left:
        case Action::Back:
            if (closeSettingsPage()) return;
            if (settingsFrom_ == Screen::Servers) { showServers(); return; }
            sidebarFocused_ = true;
            return;
        case Action::Accept:
            break;
        default:
            return;
    }

    switch (rows[(size_t)settingsRow_].action) {
        case SettingAction::Profile:
            showProfile(Screen::Settings);
            break;

        case SettingAction::RequestSetup:
            openSettingsPage(SettingsPage::Requests);
            break;

        case SettingAction::PlaybackMore:
            openSettingsPage(SettingsPage::Playback);
            break;

        case SettingAction::JellyfinServer:
            switchServer();
            break;

        case SettingAction::JellyfinAccount:
            // Asked twice: signing out means Quick Connect again.
            if (confirmSignOut_ && Platform::NowMs() < confirmUntilMs_) {
                confirmSignOut_ = false;
                signOut();
            } else {
                confirmSignOut_ = true;
                confirmUntilMs_ = Platform::NowMs() + 5000;
                toast("Press A again to sign out");
            }
            break;

        case SettingAction::RequestAlongside:
            if (settings_.requestSetup == Settings::RequestSetup::Automatic) {
                // Already the choice, so this means look again.
                seerrAutoTried_ = false;
                tryRequestServerBesideJellyfin();
                toast("Looking for Seerr beside Jellyfin");
                break;
            }
            settings_.requestSetup = Settings::RequestSetup::Automatic;
            settings_.save();
            seerrAutoTried_ = false;
            tryRequestServerBesideJellyfin();
            break;

        case SettingAction::RequestPaired:
            if (settings_.requestSetup == Settings::RequestSetup::Paired) break;
            settings_.requestSetup = Settings::RequestSetup::Paired;
            settings_.save();
            // Whatever was found beside the library is not the one they mean.
            seerr_.signOut();
            seerr_.setServer("");
            seerrAutoTried_ = true;
            rebuildSidebar();
            break;

        case SettingAction::RequestElsewhere:
            if (settings_.requestSetup == Settings::RequestSetup::Manual) break;
            settings_.requestSetup = Settings::RequestSetup::Manual;
            settings_.save();
            // What was found beside the library is not the one they mean.
            seerr_.signOut();
            seerr_.setServer("");
            seerrAutoTried_ = true;
            rebuildSidebar();
            break;

        case SettingAction::RequestAddress:
            openManualSheet(AddressFor::RequestServer, seerrFormAddress_,
                            ServerSheet::None);
            break;
        case SettingAction::RequestUser:
            beginTextEntry(KeyboardFor::RequestUser);
            searchTerm_ = seerrFormUser_;
            break;
        case SettingAction::RequestPassword:
            beginTextEntry(KeyboardFor::RequestPassword);
            searchTerm_ = seerrFormPassword_;
            break;

        case SettingAction::RequestSave:  saveRequestServer(); break;

#if BJ_VIDEO_MODES
        case SettingAction::VideoMode: {
            // Fixed when the window is created, so this waits for a relaunch,
            // the same as the screen choice above.
            std::vector<SDL_DisplayMode> modes = videoModes();
            if (modes.empty()) { toast("This console offers one mode"); break; }

            int at = -1;
            for (size_t i = 0; i < modes.size(); ++i) {
                if (modes[i].w == settings_.videoModeW &&
                    modes[i].h == settings_.videoModeH) { at = (int)i; break; }
            }
            at = (at + 1) % (int)modes.size();
            settings_.videoModeW = modes[(size_t)at].w;
            settings_.videoModeH = modes[(size_t)at].h;
            settings_.save();
            toast(videoModeLabel() + " - takes effect next launch");
            break;
        }
#endif
#if BJ_HAS_SECOND_SCREEN
        case SettingAction::Display:
            // Fixed when the window is created, so this waits for a relaunch.
            settings_.display =
                (settings_.display == Settings::Display::TvAndGamepad)
                    ? Settings::Display::TvOnly
                : (settings_.display == Settings::Display::TvOnly)
                    ? Settings::Display::GamepadOnly
                    : Settings::Display::TvAndGamepad;
            settings_.save();
            toast(std::string(DisplayLabel(settings_.display)) +
                  " - takes effect next launch");
            break;
#endif

        case SettingAction::Playback: {
            int at = 0;
            while (at < kQualityStepCount && kQualitySteps[at] != Profiles::Current().playbackHeight) {
                ++at;
            }
            do {
                at = (at + 1) % kQualityStepCount;
            } while (kPlaybackMaxHeight > 0 && kQualitySteps[at] > kPlaybackMaxHeight);
            { PlaybackEdit edit = { &Profile::playbackHeight, nullptr, kQualitySteps[at] };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            settings_.save();
            applyStreamPrefs();
            break;
        }

        case SettingAction::VideoBitrate: {
            int at = 0;
            while (at < kVideoBitrateStepCount &&
                   kVideoBitrateSteps[at] != Profiles::Current().videoBitrate) {
                ++at;
            }
            at = (at + 1) % kVideoBitrateStepCount;
            { PlaybackEdit edit = { &Profile::videoBitrate, nullptr, kVideoBitrateSteps[at] };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            settings_.save();
            applyStreamPrefs();
            break;
        }

        case SettingAction::Framerate: {
            int at = 0;
            while (at < kFramerateStepCount &&
                   kFramerateSteps[at] != Profiles::Current().maxFramerate) {
                ++at;
            }
            do {
                at = (at + 1) % kFramerateStepCount;
            } while (BJ_MAX_FRAMERATE > 0 &&
                     kFramerateSteps[at] > BJ_MAX_FRAMERATE);
            { PlaybackEdit edit = { &Profile::maxFramerate, nullptr, kFramerateSteps[at] };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            settings_.save();
            applyStreamPrefs();
            break;
        }

        case SettingAction::AudioFormat:
            // A build that decodes one format has nothing to choose between.
            if (!BJ_AUDIO_AAC) { toast("This build decodes MP3 only"); break; }
            settings_.audioFormat =
                (settings_.audioFormat == Settings::AudioFormat::Automatic)
                    ? Settings::AudioFormat::Aac
              : (settings_.audioFormat == Settings::AudioFormat::Aac)
                    ? Settings::AudioFormat::Mp3
                    : Settings::AudioFormat::Automatic;
            settings_.save();
            applyStreamPrefs();
            break;

        case SettingAction::AudioBitrate: {
            int at = 0;
            while (at < kAudioBitrateStepCount &&
                   kAudioBitrateSteps[at] != Profiles::Current().audioBitrate) {
                ++at;
            }
            at = (at + 1) % kAudioBitrateStepCount;
            { PlaybackEdit edit = { &Profile::audioBitrate, nullptr, kAudioBitrateSteps[at] };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            settings_.save();
            applyStreamPrefs();
            break;
        }

        case SettingAction::VideoAudioWhenLocked:
            { PlaybackEdit edit = { nullptr, &Profile::videoAudioWhenLocked,
                                    Profiles::Current().videoAudioWhenLocked ? 0 : 1 };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            settings_.save();
            break;
        case SettingAction::AutoplayNext:
            { PlaybackEdit edit = { nullptr, &Profile::autoplayNext,
                                    Profiles::Current().autoplayNext ? 0 : 1 };
              Profiles::Update(ApplyPlaybackEdit, &edit); }
            break;
        case SettingAction::Diagnostics:
            settings_.diagnostics = !settings_.diagnostics;
            settings_.save();
            Log::SetVerbose(settings_.diagnostics);
            if (!settings_.diagnostics) showDebug_ = false;
            break;

        case SettingAction::DiagnosticsNote:
            break;

        case SettingAction::About:
            screen_ = Screen::About;
            break;

        case SettingAction::Heading:
            break;
#if !BJ_HAS_SECOND_SCREEN
        case SettingAction::Display:
            break;
#endif
#if !BJ_VIDEO_MODES
        case SettingAction::VideoMode:
            break;
#endif
    }

}

void App::handleHomeAction(Action action)
{
    if (handleServiceTabs(action)) return;
    if (action == Action::Refresh) {
        if (showingSeerr_) loadDiscover();
        else               loadHome();
        return;
    }

    if (handleSidebarNav(action, !homeRows_.empty())) return;

    if (homeRows_.empty()) { sidebarFocused_ = true; return; }
    HomeRow& row = homeRows_[homeRow_];

    switch (action) {
        case Action::Left:
            if (row.focus > 0) --row.focus;
            else sidebarFocused_ = true;
            break;
        case Action::Right:
            if (row.focus + 1 < (int)row.items.size()) ++row.focus;
            break;
        case Action::Up:
            if (homeRow_ > 0) --homeRow_;
            clampHomeScroll();
            break;
        case Action::Down:
            if (homeRow_ + 1 < (int)homeRows_.size()) ++homeRow_;
            clampHomeScroll();
            break;
        case Action::PageUp:
            row.focus = (row.focus > homeColumns()) ? row.focus - homeColumns() : 0;
            break;
        case Action::PageDown:
            row.focus = (row.focus + homeColumns() < (int)row.items.size())
                      ? row.focus + homeColumns()
                      : (int)row.items.size() - 1;
            break;
        case Action::Back:
            sidebarFocused_ = true;
            break;
        case Action::Accept:
            if (row.focus < (int)row.items.size()) {
                const JfItem item = row.items[row.focus];
                if (openMusicItem(item, row.items, row.focus)) break;
                // The same door as a library tile, or the page arrives
                // with no overview, no cast and nothing like it.
                detailStack_.clear();
                openDetailItem(item);
            }
            break;
        default: break;
    }

    const int columns = homeColumns();
    const int stride  = homeTileStride();
    for (size_t r = 0; r < homeRows_.size(); ++r) {
        HomeRow& row = homeRows_[r];
        std::map<int, Shelf>::iterator it = shelves_.find((int)r);
        if (it == shelves_.end() || row.items.empty()) continue;
        Shelf& shelf = it->second;

        const float least = (float)((row.focus - columns + 1) * stride);
        const float most  = (float)(row.focus * stride);
        if (shelf.offset < least) shelf.offset = least;
        if (shelf.offset > most)  shelf.offset = most;
        if (shelf.offset > shelf.maxOffset) shelf.offset = shelf.maxOffset;
        if (shelf.offset < 0.0f)            shelf.offset = 0.0f;
        shelf.velocity = 0.0f;
    }
}

bool App::onSearchScreen() const
{
    return !drill_ &&
           libraryIndex_ >= 0 && libraryIndex_ < (int)sidebar_.size() &&
           sidebar_[libraryIndex_].kind == SidebarEntry::Kind::Search;
}

void App::beginDrill()
{
    drill_       = true;
    drillReturn_ = screen_;
    navStack_.clear();
    sidebarFocused_ = false;
    screen_      = Screen::Browse;
}

bool App::endDrill()
{
    if (!drill_) return false;
    drill_  = false;
    // Search lives on Browse, so going back to it is only dropping the flag.
    screen_ = drillReturn_;
    if (screen_ == Screen::Home && homeRows_.empty() && !homeLoading_) loadHome();
    return true;
}

void App::openDetailSeries()
{
    const JfItem series = detailItem_;
    beginDrill();
    loadSeasons(series.id, series.name);
}

namespace {

// The last row holds the wide keys, handled by name.
const char* const kKeyRows[] = {
    "1234567890.",
    "abcdefghijk",
    "lmnopqrstuv",
    "wxyz-_:/'&@",
};
constexpr int kKeyRowCount = 4;
constexpr int kKeyColCount = 11;

// Row 4: shift, space, backspace, done.
constexpr int kActionRow = kKeyRowCount;
constexpr int kActionCount = 4;

// Letters only. There is no second symbol layout behind the other rows.
char ShiftedKey(char key, bool shifted)
{
    if (!shifted || key < 'a' || key > 'z') return key;
    return (char)(key - 'a' + 'A');
}

}  // namespace

std::string App::requestServerSummary() const
{
    if (!seerr_.configured()) return "not set up";

    std::string where = seerr_.baseUrl();
    if (where.rfind("http://", 0) == 0) where = where.substr(7);
    if (!seerr_.userName().empty()) return seerr_.userName() + " at " + where;
    return where;
}

bool App::onScreenKeyboardWanted() const
{
#if defined(__WIIU__) || defined(_XBOX)
    return true;
#else
    // Follows whatever was last used, so picking up a pad mid-session
    // brings the drawn keyboard with it.
    if (SchemeIsTouch(inputScheme_)) return false;
    return inputScheme_ != InputScheme::Keyboard;
#endif
}

void App::beginTextEntry(KeyboardFor purpose, const std::string& seed)
{
    keyboardFor_    = purpose;
    searchTerm_     = seed;
    textCaret_      = searchTerm_.size();
    sidebarFocused_ = false;
    keyRow_ = 1;
    keyCol_ = 0;
    keyShift_ = false;

    if (onScreenKeyboardWanted()) {
        keyboardOpen_ = true;
        typingDirect_ = false;
        return;
    }
    keyboardOpen_ = false;
    typingDirect_ = true;
    SDL_StartTextInput();
}

void App::commitTextEntry()
{
    if (typingDirect_) { typingDirect_ = false; SDL_StopTextInput(); }
    keyboardOpen_ = false;

    switch (keyboardFor_) {
        case KeyboardFor::RequestUser:
            seerrFormUser_ = searchTerm_;
            searchTerm_.clear();
            break;
        case KeyboardFor::RequestPassword:
            seerrFormPassword_ = searchTerm_;
            searchTerm_.clear();
            break;
        case KeyboardFor::SignInUser:
            signInUser_ = searchTerm_;
            searchTerm_.clear();
            break;
        case KeyboardFor::SignInPassword:
            signInPassword_ = searchTerm_;
            searchTerm_.clear();
            break;
        case KeyboardFor::ManualHost: {
            // A whole URL typed here is split rather than rejected. A
            // port already set stays unless what was typed names one.
            const std::string port = manualPort_;
            seedManualFrom(searchTerm_);
            if (manualPort_.empty()) manualPort_ = port;
            searchTerm_.clear();
            return;
        }
        case KeyboardFor::ManualPort: {
            std::string digits;
            for (char c : searchTerm_) if (c >= '0' && c <= '9') digits += c;
            manualPort_ = digits;
            searchTerm_.clear();
            return;
        }
        case KeyboardFor::ServerLabel:
            // Blank falls back to what the server calls itself.
            editProfile_.label = Trimmed(searchTerm_);
            searchTerm_.clear();
            keepEditedProfile();
            break;
        case KeyboardFor::ProfileName: {
            const std::string name = Trimmed(searchTerm_);
            searchTerm_.clear();
            ProfileEdit edit = { &name, nullptr, nullptr, nullptr, nullptr };
            Profiles::Update(ApplyProfileEdit, &edit);
            break;
        }
        case KeyboardFor::TmdbKey: {
            const std::string key = Trimmed(searchTerm_);
            searchTerm_.clear();
            ProfileEdit edit = { nullptr, nullptr, &key, nullptr, nullptr };
            Profiles::Update(ApplyProfileEdit, &edit);
            configureWatch();
            // A key changes which backend answers these.
            pickerProviders_.clear();
            pickerRegions_.clear();
            break;
        }
        case KeyboardFor::Search:
            searchDueMs_ = 0;
            if (!searchTerm_.empty()) runSearch(searchTerm_);
            break;
    }
}

void App::cancelTextEntry()
{
    if (typingDirect_) { typingDirect_ = false; SDL_StopTextInput(); }
    keyboardOpen_ = false;
    if (keyboardFor_ != KeyboardFor::Search) keyboardFor_ = KeyboardFor::Search;
}

void App::applyStreamPrefs()
{
    JellyfinClient::StreamPrefs prefs;
    prefs.videoBitrate = Profiles::Current().videoBitrate;
    prefs.maxFramerate = Profiles::Current().maxFramerate;
    prefs.audioBitrate = Profiles::Current().audioBitrate;
    switch (settings_.audioFormat) {
        case Settings::AudioFormat::Aac: prefs.audioCodecs = "aac"; break;
        case Settings::AudioFormat::Mp3: prefs.audioCodecs = "mp3"; break;
        case Settings::AudioFormat::Automatic: break;
    }
    client_.setStreamPrefs(prefs);
}

void App::saveRequestServer()
{
    if (seerrFormAddress_.empty()) { toast("Set an address first"); return; }

    const std::string address = seerrFormAddress_;
    const std::string user    = seerrFormUser_;
    const std::string pass    = seerrFormPassword_;
    // A reverse proxy in front of Seerr is the same machine under a name
    // nothing can guess, so the address is given and the sign in is not.
    const bool paired = (settings_.requestSetup == Settings::RequestSetup::Paired);

    if (paired && !client_.signedIn()) {
        toast("Sign in to Jellyfin first");
        return;
    }

    toast("Signing in");
    pool_.submit([this, address, user, pass, paired] {
        // A copy, so a test that fails leaves the live one alone.
        SeerrClient probe;
        probe.setServer(address);

        std::string error;
        bool ok = false;
        if (paired) {
            ok = probe.signInWithJellyfin(client_, error);
        } else if (user.empty() && pass.empty()) {
            ok = probe.reachable(error);
            if (ok) { ok = false; error = "Reached it. Now a user name and password"; }
        } else {
            ok = probe.signInWithPassword(user, pass, error, false);
        }

        if (!ok) {
            pool_.post([this, error] { toast(error); });
            return;
        }

        seerr_.setServer(address);
        std::string signInError;
        const bool signedIn = paired
                            ? seerr_.signInWithJellyfin(client_, signInError)
                            : seerr_.signInWithPassword(user, pass, signInError);
        if (!signedIn) {
            pool_.post([this, signInError] { toast(signInError); });
            return;
        }
        pool_.post([this] {
            toast("Saved");
            rebuildSidebar();
        });
    });
}

void App::tryRequestServerBesideJellyfin()
{
    // Guessing would reach the wrong machine and sign in to it.
    if (settings_.requestServerByHand()) return;
    if (seerrAutoTried_ || seerr_.configured() || !client_.signedIn()) return;
    seerrAutoTried_ = true;

    // The profile's own answer first: a Seerr behind a different name is
    // what guessing gets wrong.
    std::string guess;
    for (const JfSavedServer& saved : savedServers_) {
        if (!ProfileHas(saved, client_.serverUrl())) continue;
        if (saved.seerrSetup != 0 && !saved.seerrUrl.empty()) {
            guess = saved.seerrUrl;
        }
        break;
    }
    if (guess.empty()) guess = SeerrClient::GuessAddressFor(client_);
    if (guess.empty()) return;

    pool_.submit([this, guess] {
        // Only where the library is, not a search of the network.
        seerr_.setServer(guess);
        std::string error;
        if (!seerr_.signInWithJellyfin(client_, error)) {
            LOGF("[seerr] nothing at %s: %s", guess.c_str(), error.c_str());
            seerr_.setServer("");
            return;
        }
        pool_.post([this] {
            LOGF("[seerr] signed in beside the library");
            rebuildSidebar();
        });
    });
}

void App::beginRequestServer()
{
    openManualSheet(AddressFor::RequestServer, seerrFormAddress_,
                    ServerSheet::None);
}

void App::commitRequestServer()
{
    std::string address = searchTerm_;
    searchTerm_.clear();
    keyboardFor_ = KeyboardFor::Search;
    keyboardOpen_ = false;

    while (!address.empty() && address.back() == ' ') address.pop_back();
    if (address.empty()) return;

    seerr_.setServer(address);
    seerrCode_.clear();
    toast("Reaching the request server");

    pool_.submit([this] {
        std::string error;
        if (!seerr_.reachable(error)) {
            pool_.post([this, error] { toast(error); });
            return;
        }
        std::string code;
        if (!seerr_.quickConnectStart(code, error)) {
            pool_.post([this, error] { toast(error); });
            return;
        }
        pool_.post([this, code] {
            seerrCode_       = code;
            seerrPollAtMs_   = Platform::NowMs() + 2000;
            seerrDeadlineMs_ = Platform::NowMs() + 5 * 60 * 1000;
        });
    });
}

void App::pollRequestQuickConnect()
{
    if (seerrCode_.empty() || seerrPollInFlight_) return;

    const uint64_t now = Platform::NowMs();
    if (now > seerrDeadlineMs_) {
        seerrCode_.clear();
        seerr_.quickConnectCancel();
        toast("The code expired");
        return;
    }
    if (now < seerrPollAtMs_) return;

    seerrPollAtMs_ = now + 2000;
    seerrPollInFlight_ = true;
    pool_.submit([this] {
        std::string error;
        const bool approved = seerr_.quickConnectApproved(error);
        std::string finishError;
        const bool done = approved && seerr_.quickConnectFinish(finishError);
        pool_.post([this, approved, done, error, finishError] {
            seerrPollInFlight_ = false;
            if (!approved) {
                // An expired code is the only failure worth interrupting for.
                if (!error.empty()) { seerrCode_.clear(); toast(error); }
                return;
            }
            seerrCode_.clear();
            if (!done) { toast(finishError); return; }
            toast("Seerr ready");
            rebuildSidebar();
        });
    });
}

void App::beginSearch()
{
    curKind_  = LevelKind::Library;
    curTitle_ = "Search";
    navStack_.clear();
    drill_ = false;
    searchOnField_  = true;
    searchScrollPx_ = 0.0f;
    beginTextEntry(KeyboardFor::Search, searchAsked_);
}

void App::handleKeyboardAction(Action action)
{
    switch (action) {
        case Action::Up:
            if (keyRow_ > 0) {
                const bool leavingActions = (keyRow_ == kActionRow);
                --keyRow_;
                if (leavingActions) {
                    static const int kColumnUnderAction[3] = { 1, 5, 8 };
                    keyCol_ = kColumnUnderAction[keyCol_ < 3 ? keyCol_ : 2];
                }
            }
            break;
        case Action::Down:
            if (keyRow_ < kActionRow) {
                ++keyRow_;
                // Three wide keys down there, not ten narrow ones.
                if (keyRow_ == kActionRow && keyCol_ > kActionCount - 1) {
                    keyCol_ = kActionCount - 1;
                }
            }
            break;
        case Action::Left:
            if (keyCol_ > 0) --keyCol_;
            break;
        case Action::Right: {
            const int limit = (keyRow_ == kActionRow) ? kActionCount - 1
                                                      : kKeyColCount - 1;
            if (keyCol_ < limit) ++keyCol_;
            break;
        }
        case Action::Accept:
            if (keyRow_ == kActionRow) {
                switch (keyCol_) {
                    case 0: keyShift_ = !keyShift_; return;
                    case 1: searchTerm_ += ' '; textCaret_ = searchTerm_.size(); break;
                    case 2:
                        searchTerm_.erase(Utf8Prev(searchTerm_,
                                                   searchTerm_.size()));
                        textCaret_ = searchTerm_.size();
                        break;
                    case 3:
                        if (keyboardFor_ != KeyboardFor::Search) {
                            commitTextEntry();
                            return;
                        }
                        keyboardOpen_ = false;
                        break;
                }
            } else if (keyCol_ < kKeyColCount) {
                searchTerm_ += ShiftedKey(kKeyRows[keyRow_][keyCol_], keyShift_);
                textCaret_ = searchTerm_.size();
            }
            if (keyboardFor_ != KeyboardFor::Search) break;
            searchTyped(searchTerm_);
            break;
        case Action::Options:   // X toggles case without leaving the letters
            keyShift_ = !keyShift_;
            return;
        case Action::Refresh:   // Y is a quicker backspace
            if (!searchTerm_.empty()) {
                searchTerm_.erase(Utf8Prev(searchTerm_, searchTerm_.size()));
                textCaret_ = searchTerm_.size();
                if (keyboardFor_ != KeyboardFor::Search) break;
                searchTyped(searchTerm_);
            }
            break;
        case Action::Back:
        case Action::Menu:
            keyboardOpen_ = false;
            break;
        default:
            break;
    }
}

void App::drawKeyboard()
{
    const int gap = 8;
    const int area = logicalW_ - contentLeft_ - 40;
    int keyW = (area - (kKeyColCount - 1) * gap) / kKeyColCount;
    if (keyW > 62) keyW = 62;
    const int keyH = (keyW * 54) / 62;

    const int gridW = kKeyColCount * keyW + (kKeyColCount - 1) * gap;
    const int originX = contentLeft_ + (logicalW_ - contentLeft_ - gridW) / 2;
    const int originY = kTopBarHeight + 108;

    const SDL_Rect panel = { originX - 20, originY - 20, gridW + 40,
                             (kKeyRowCount + 1) * (keyH + gap) + 32 };
    render_.fillRoundedRect(panel, 12, Palette::Panel);
    render_.strokeRect(panel, Palette::PanelHi, 2);

    for (int row = 0; row < kKeyRowCount; ++row) {
        for (int col = 0; col < kKeyColCount; ++col) {
            const SDL_Rect key = { originX + col * (keyW + gap),
                                   originY + row * (keyH + gap), keyW, keyH };
            noteZone(key, HitZone::Kind::Key, row * 100 + col);
            const bool focused = (row == keyRow_ && col == keyCol_);
            render_.fillRoundedRect(key, 6, focused ? Palette::Accent : Palette::PanelHi);
            const char letter[2] = { ShiftedKey(kKeyRows[row][col], keyShift_),
                                     '\0' };
            render_.drawText(letter, key.x + keyW / 2, key.y + 12,
                             FontSize::Body, Palette::Text, Align::Center);
        }
    }

    // Space, backspace and done, sized to what they say.
    const int actionY = originY + kKeyRowCount * (keyH + gap);
    // Proportions of the grid, so these shrink with the keys above them.
    const struct { const char* label; int width; } actions[] = {
        { "Shift",  (gridW * 1) / 5 },  { "Space",  (gridW * 3) / 10 },
        { "Delete", (gridW * 1) / 4 },  { "Done",   (gridW * 1) / 4 },
    };
    int x = originX;
    for (int i = 0; i < kActionCount; ++i) {
        const SDL_Rect key = { x, actionY, actions[i].width, keyH };
        noteZone(key, HitZone::Kind::Key, kActionRow * 100 + i);
        const bool focused = (keyRow_ == kActionRow && keyCol_ == i);
        // Lit while on, so the key and the letters above it agree.
        const bool lit = focused || (i == 0 && keyShift_);
        render_.fillRoundedRect(key, 6, lit ? Palette::Accent : Palette::PanelHi);
        render_.drawText(actions[i].label, key.x + actions[i].width / 2, key.y + 12,
                         FontSize::Body, Palette::Text, Align::Center);
        x += actions[i].width + gap;
    }
}

// Nothing is asked until the typing stops. What is on screen stays there
// meanwhile.
void App::searchTyped(const std::string& term)
{
    searchPending_ = term;
    if (term.empty()) {
        searchDueMs_ = 0;
        searchRows_.clear();
        searchAsked_.clear();
        searchWaiting_ = 0;
        searchLibraryError_.clear();
        searchRequestError_.clear();
        return;
    }
    searchDueMs_ = Platform::NowMs() + kSearchQuietMs;
}

// Anything the library already has is dropped from the groups below,
// matched on TMDB id, or on name and year where there is none.
void App::regroupSearch(const std::vector<JfItem>& library,
                        const std::vector<JfItem>& elsewhere)
{
    searchRows_.clear();

    if (!library.empty()) {
        HomeRow row;
        row.kind  = HomeRow::Kind::Library;
        row.title = "In your library";
        row.items = library;
        searchRows_.push_back(row);
    }

    HomeRow request;
    request.kind  = HomeRow::Kind::Requestable;
    request.title = "Discover";
    for (size_t i = 0; i < elsewhere.size(); ++i) {
        const JfItem& candidate = elsewhere[i];
        bool owned = false;
        for (size_t k = 0; k < library.size(); ++k) {
            const JfItem& have = library[k];
            if (!candidate.tmdbId.empty() && candidate.tmdbId == have.tmdbId) {
                owned = true;
                break;
            }
            if (candidate.tmdbId.empty() && have.tmdbId.empty() &&
                candidate.name == have.name &&
                candidate.productionYear == have.productionYear) {
                owned = true;
                break;
            }
        }
        if (!owned) request.items.push_back(candidate);
    }
    if (!request.items.empty()) searchRows_.push_back(request);

    // The two service groups are not filled yet.

    if (searchRow_ >= (int)searchRows_.size()) {
        searchRow_ = (int)searchRows_.size() - 1;
    }
    if (searchRow_ < 0) searchRow_ = 0;
    for (size_t r = 0; r < searchRows_.size(); ++r) {
        HomeRow& row = searchRows_[r];
        if (row.focus >= (int)row.items.size()) {
            row.focus = (int)row.items.size() - 1;
        }
        if (row.focus < 0) row.focus = 0;
    }
}

void App::runSearch(const std::string& term)
{
    if (term.empty()) return;

    searchAsked_   = term;
    searchRunning_ = true;
    const int serial = ++searchSerial_;
    searchLibraryError_.clear();
    searchRequestError_.clear();

    // Everything reachable at once. Outside the library a request server
    // answers if there is one, TMDB if there is a key.
    configureWatch();
    const bool askRequests = seerr_.configured();
    const bool askTmdb     = !askRequests && watch_.complete();
    // Last resort. Some servers keep this endpoint for administrators,
    // so it is tried and not relied on.
    const bool askServer   = !askRequests && !askTmdb;
    searchWaiting_ = 2;

    // Serialled, so a reply to an older question is dropped and the two
    // group together whichever order they land in.
    pool_.submit([this, term, serial] {
        std::string error;
        std::vector<JfItem> found = client_.search(term, error);
        LOGV("[search] library \"%s\": %lu result(s)%s%s", term.c_str(),
             (unsigned long)found.size(), error.empty() ? "" : " - ",
             error.c_str());
        pool_.post([this, found, error, serial] {
            if (serial != searchSerial_) return;
            searchLibrary_      = found;
            searchLibraryError_ = error;
            if (--searchWaiting_ <= 0) {
                searchRunning_ = false;
                regroupSearch(searchLibrary_, searchElsewhere_);
            }
        });
    });

    pool_.submit([this, term, serial, askRequests, askTmdb, askServer] {
        std::string error;
        std::vector<JfItem> found;
        if (askRequests) {
            found = seerr_.search(term, error);
        } else if (askTmdb) {
            watch_.search(term, BJ_POSTER_WIDTH, found, error);
        } else if (askServer) {
            found = client_.remoteSearch(term, error);
            error.clear();
        }
        LOGV("[search] elsewhere \"%s\": %lu result(s)%s%s", term.c_str(),
             (unsigned long)found.size(), error.empty() ? "" : " - ",
             error.c_str());
        pool_.post([this, found, error, serial] {
            if (serial != searchSerial_) return;
            searchElsewhere_    = found;
            searchRequestError_ = error;
            if (--searchWaiting_ <= 0) {
                searchRunning_ = false;
                regroupSearch(searchLibrary_, searchElsewhere_);
            }
        });
    });
}

void App::handleBrowseAction(Action action)
{
    if (browseMenuOpen_) { handleBrowseMenuAction(action); return; }
    if (onSearchScreen()) { handleSearchAction(action); return; }

    if (musicOpen_ && haveMusic_ && !drilledIn() && !sidebarFocused_ &&
        (action == Action::PageUp || action == Action::PageDown)) {
        const int step = (action == Action::PageDown) ? 1 : -1;
        musicSection_ = (musicSection_ + step + kMusicSectionCount) %
                        kMusicSectionCount;
        loadMusicSection(musicSection_, musicLibraryId_);
        return;
    }

    // A list of songs plays as a whole, in order or not.
    if (curKind_ == LevelKind::Tracks && !items_.empty() && !sidebarFocused_) {
        if (action == Action::Menu) {
            queueShuffle_ = false;
            playQueue(items_, 0);
            return;
        }
        if (action == Action::Options) {
            queueShuffle_ = true;
            playQueue(items_, 0);
            return;
        }
    }

    // For a library, not a season listing.
    const bool discovering = (activeSource_ == MediaSource::Seerr);
    const bool genreApplies = discovering && !discoverGenres_.empty();
    if (action == Action::Options && curKind_ == LevelKind::Library &&
        (genreApplies || (!discovering && !curParentId_.empty()))) {
        browseMenuOpen_ = true;
        browseMenuTab_  = 0;
        browseMenuRow_  = 0;
        return;
    }

    if (handleServiceTabs(action)) return;

    // The server never answered: the page is two buttons, and the bar under
    // the sidebar is still there for settings or another server.
    if (serverUnreachable()) {
        if (action == Action::Refresh ||
            (action == Action::Accept && !sidebarFocused_)) {
            reconnect(client_.serverUrl());
        } else if (action == Action::Options) {
            showServers();
        } else {
            handleSidebarNav(action, true);
            if (action == Action::Left || action == Action::Back) {
                sidebarFocused_ = true;
            }
        }
        return;
    }

    if (action == Action::Refresh) {
        switch (curKind_) {
            case LevelKind::Library:
                // Refresh means ask the server, not the copy kept from last time.
                if (!curParentId_.empty()) itemsCache_.erase(browseCacheKey(curParentId_));
                openSidebarEntry(libraryIndex_);
                break;
            case LevelKind::Seasons:  loadSeasons(curSeriesId_, curTitle_); break;
            case LevelKind::Episodes: loadEpisodes(curSeriesId_, curParentId_,
                                                   curTitle_); break;
            case LevelKind::Folder: {
                // A Seerr genre list is a Folder too, and its id means
                // nothing to Jellyfin.
                std::string discoverPath;
                if (!ParseSeerrPathId(curParentId_, discoverPath)) {
                    loadFolder(curParentId_, curTitle_);
                }
                break;
            }
            case LevelKind::Albums:
            case LevelKind::Artists:
            case LevelKind::Genres:
            case LevelKind::Playlists:
                if (!drilledIn()) openSidebarEntry(libraryIndex_);
                break;
            case LevelKind::Tracks:
                break;   // already in hand, from the album or playlist
        }
        return;
    }

    if (handleSidebarNav(action, !items_.empty())) return;

    const GridMetrics grid = gridMetrics();
    const int columns = (curKind_ == LevelKind::Tracks) ? 1 : grid.columns;
    const int rows    = (curKind_ == LevelKind::Tracks)
                      ? std::max(1, (logicalH_ - kTopBarHeight - kHintBarHeight)
                                        / kTrackRowHeight)
                      : grid.visibleRows;
    const int count = (int)items_.size();
    if (count == 0) { sidebarFocused_ = true; return; }

    switch (action) {
        case Action::Left:
            // Stepping off the left edge is how you get back to the sidebar.
            if (itemIndex_ % columns == 0) sidebarFocused_ = true;
            else --itemIndex_;
            break;
        case Action::Right:
            if (itemIndex_ + 1 < count && (itemIndex_ + 1) % columns != 0)
                ++itemIndex_;
            else if ((itemIndex_ + 1) % columns == 0 && itemIndex_ + 1 < count)
                ++itemIndex_;   // wrap to the start of the next row
            break;
        case Action::Up:
            if (itemIndex_ >= columns) itemIndex_ -= columns;
            break;
        case Action::Down:
            if (itemIndex_ + columns < count) itemIndex_ += columns;
            else if (itemIndex_ / columns < (count - 1) / columns)
                itemIndex_ = count - 1;   // ragged last row
            break;
        case Action::PageUp:
            itemIndex_ = std::max(0, itemIndex_ - columns * rows);
            break;
        case Action::PageDown:
            itemIndex_ = std::min(count - 1,
                                  itemIndex_ + columns * rows);
            break;
        case Action::Accept:
            enterItem(itemIndex_);
            break;
        case Action::Back:
            // Back climbs out of a series before it leaves the library.
            if (popLevel()) return;
            if (endDrill()) return;
#if BJ_HANDHELD
            // There is no visible sidebar focus on a phone, so moving it
            // looks like the press did nothing. The page above a library is
            // Home.
            backToHome();
            return;
#else
            sidebarFocused_ = true;
#endif
            break;
        default: break;
    }
    clampGridScroll();
    maybeLoadMore();
}

void App::requestDetailItem()
{
    const JfItem item = detailItem_;
    toast("Requesting " + item.name);
    pool_.submit([this, item] {
        std::string error;
        const bool ok = seerr_.request(item, error);
        pool_.post([this, item, ok, error] {
            toast(ok ? ("Requested " + item.name)
                     : (error.empty() ? "The request was refused" : error));
            if (!ok) return;
            for (JfItem& row : items_) {
                if (row.id == item.id) row.requestStatus = 2;
            }
            for (HomeRow& hr : homeRows_) {
                for (JfItem& row : hr.items) {
                    if (row.id == item.id) row.requestStatus = 2;
                }
            }
            detailItem_.requestStatus = 2;
        });
    });
}

void App::toggleDetailFavorite()
{
    const bool nowFavorite = !detailItem_.isFavorite;
    const std::string itemId = detailItem_.id;
    detailItem_.isFavorite = nowFavorite;
    for (JfItem& item : items_) {
        if (item.id == itemId) item.isFavorite = nowFavorite;
    }
    toast(nowFavorite ? "Added to favorites" : "Removed from favorites");
    pool_.submit([this, itemId, nowFavorite] {
        client_.setFavorite(itemId, nowFavorite);
    });
}

void App::toggleDetailWatched()
{
    const bool nowPlayed = !detailItem_.played;
    const std::string itemId = detailItem_.id;
    detailItem_.played = nowPlayed;
    detailItem_.resumeTicks = nowPlayed ? 0 : detailItem_.resumeTicks;
    detailItem_.playedFraction = nowPlayed ? 1.0 : 0.0;
    for (JfItem& item : items_) {
        if (item.id == itemId) {
            item.played = nowPlayed;
            item.resumeTicks = detailItem_.resumeTicks;
            item.playedFraction = detailItem_.playedFraction;
        }
    }
    toast(nowPlayed ? "Marked watched" : "Marked unwatched");
    pool_.submit([this, itemId, nowPlayed] {
        client_.markPlayed(itemId, nowPlayed);
    });
}

void App::activateDetailDeed(const DetailDeed& deed)
{
#if BJ_HAS_BROWSER
    if (deed.kind == HitZone::Kind::Trailer) {
        if (!detailItem_.trailerUrl.empty() &&
            SDL_OpenURL(detailItem_.trailerUrl.c_str()) != 0) {
            toast("Nothing here can open that link");
        }
        return;
    }
#endif
    switch (deed.action) {
        case Action::Accept:
            if (detailItem_.source == MediaSource::Seerr) requestDetailItem();
            else if (detailItem_.type == "Series")        openDetailSeries();
            else                                          startPlayback(detailItem_, false);
            break;
        case Action::Refresh: startPlayback(detailItem_, true); break;
        case Action::Options: toggleDetailFavorite(); break;
        case Action::Menu:    toggleDetailWatched();  break;
        default: break;
    }
}

void App::handleDetailAction(Action action)
{
    // The shelf is at the foot of the page, so the bottom of the scroll is
    // where the stick moves into it rather than pushing at nothing.
    const bool haveShelf = !detailSimilar_.empty();
    const int  body      = logicalH_ - kTopBarHeight - kHintBarHeight;
    const float most     = (float)(detailHeight_ > body ? detailHeight_ - body : 0);

    if (action == Action::Down) {
        if (haveShelf && detailSimilarFocus_ < 0 && detailScrollPx_ >= most) {
            detailSimilarFocus_ = 0;
            return;
        }
        if (detailSimilarFocus_ >= 0) return;
        scrollBy(90.0f);
        return;
    }
    if (action == Action::Up) {
        if (detailSimilarFocus_ >= 0) { detailSimilarFocus_ = -1; return; }
        scrollBy(-90.0f);
        return;
    }
    // Left and right walk the circles under the title, so a pad reaches
    // favorite and watched rather than only the buttons that shortcut them.
    if (detailSimilarFocus_ < 0 &&
        (action == Action::Left || action == Action::Right)) {
        DetailDeed deeds[kMaxDetailDeeds];
        const int count = detailDeeds(deeds);
        if (detailActionFocus_ >= count) detailActionFocus_ = count - 1;
        if (count > 0) {
            detailActionFocus_ += (action == Action::Right) ? 1 : -1;
            if (detailActionFocus_ < 0)      detailActionFocus_ = 0;
            if (detailActionFocus_ >= count) detailActionFocus_ = count - 1;
        }
        return;
    }
    if (detailSimilarFocus_ < 0 && action == Action::Accept) {
        DetailDeed deeds[kMaxDetailDeeds];
        const int count = detailDeeds(deeds);
        // The row changes under the focus: Mark watched takes Start over
        // away, and the full record can add a trailer. Clamped rather than
        // falling through to Play, which is not what was on screen.
        if (detailActionFocus_ >= count) detailActionFocus_ = count - 1;
        if (detailActionFocus_ < 0 && count > 0) detailActionFocus_ = 0;
        if (detailActionFocus_ >= 0) {
            activateDetailDeed(deeds[detailActionFocus_]);
            return;
        }
    }
    if (detailSimilarFocus_ >= 0 &&
        (action == Action::Left || action == Action::Right)) {
        const int last = (int)detailSimilar_.size() - 1;
        detailSimilarFocus_ += (action == Action::Right) ? 1 : -1;
        if (detailSimilarFocus_ < 0)    detailSimilarFocus_ = 0;
        if (detailSimilarFocus_ > last) detailSimilarFocus_ = last;
        return;
    }
    if (detailSimilarFocus_ >= 0) {
        if (action == Action::Back) { detailSimilarFocus_ = -1; return; }
        if (action == Action::Accept) {
            const JfItem next = detailSimilar_[(size_t)detailSimilarFocus_];
            detailStack_.push_back(detailItem_);
            openDetailItem(next);
            return;
        }
        // Favorite and watched still mean the title being looked at.
    }

    // A Seerr item is not in the library, so it can only be asked for.
    if (detailItem_.source == MediaSource::Seerr) {
        if (action == Action::Back) { leaveDetail(); return; }
        if (action == Action::Accept) requestDetailItem();
        return;
    }

    switch (action) {
        case Action::Back:
            leaveDetail();
            break;
        case Action::Accept:
            if (detailItem_.type == "Series") openDetailSeries();
            else                              startPlayback(detailItem_, false);
            break;
        case Action::Refresh:
            // Y starts again from the beginning when a resume point exists.
            if (detailItem_.type != "Series") startPlayback(detailItem_, true);
            break;
        case Action::Options:
            toggleDetailFavorite();
            break;
        case Action::Menu:
            toggleDetailWatched();
            break;
        default: break;
    }
}

// ------------------------------------------------------------- geometry

App::GridMetrics App::gridMetrics() const
{
    GridMetrics g{};
    const int padding   = 40;
    const int available = logicalW_ - contentLeft_ - padding * 2;

    g.originX = contentLeft_ + padding;
    g.originY = kTopBarHeight + 18;
    g.gapX    = 24;
    // Two lines of label live in this gap: title, then year. At 44 the year
    // was overlapped by the next row of posters, and at 60 it touched them,
    // so a caption read as belonging to the row below.
    g.gapY    = 76;

    // A breadcrumb sits above the grid once the user is inside a series.
    if (!navStack_.empty()) g.originY += 40;

    // The search field occupies the top of the content area, and results
    // were being drawn straight over it.
    if (onSearchScreen()) g.originY += 76;

    // Stills are 16:9 and sleeves are square, so each keeps its shape.
    const bool episodes = (curKind_ == LevelKind::Episodes);
    const bool square   = (curKind_ == LevelKind::Albums ||
                           curKind_ == LevelKind::Artists ||
                           curKind_ == LevelKind::Genres ||
                           curKind_ == LevelKind::Playlists);
    g.columns    = episodes ? 3 : kGridColumns;
    if (square) {
        g.columns = kGridColumns + 1;
        if (g.columns > BJ_MAX_GRID_COLUMNS) g.columns = BJ_MAX_GRID_COLUMNS;
    }
#if BJ_HANDHELD
    // From the space, not a constant: four is right beside a docked
    // sidebar and far too many upright.
    const int wanted = square ? 180 : 200;
    int fits = available / wanted;
    if (fits < 2)          fits = 2;
    if (fits > g.columns)  fits = g.columns;
    g.columns = fits;
#endif
    g.tileWidth  = (available - g.gapX * (g.columns - 1)) / g.columns;
    g.tileHeight = episodes ? (g.tileWidth * 9) / 16
                 : square   ? g.tileWidth
                            : (g.tileWidth * 3) / 2;

    const int bodyHeight = logicalH_ - g.originY - kHintBarHeight - 8;
    const int rowStride  = g.tileHeight + g.gapY;
    g.visibleRows = std::max(1, bodyHeight / rowStride);
    return g;
}

void App::clampGridScroll()
{
    if (items_.empty()) { gridScrollTargetPx_ = 0.0f; return; }

    if (curKind_ == LevelKind::Tracks) {
        const int listBody = logicalH_ - kTopBarHeight - 24 - kHintBarHeight - 12;
        const int header   = drilledIn() ? trackHeaderHeight() : 0;
        const int rowTop    = header + itemIndex_ * kTrackRowHeight;
        const int rowBottom = rowTop + kTrackRowHeight;

        float target = gridScrollTargetPx_;
        if ((float)rowTop < target)                target = (float)rowTop;
        if ((float)rowBottom > target + listBody)  target = (float)(rowBottom - listBody);

        const float maxScroll = (float)std::max(
            0, header + (int)items_.size() * kTrackRowHeight - listBody);
        if (target > maxScroll) target = maxScroll;
        if (target < 0.0f)      target = 0.0f;
        gridScrollTargetPx_ = target;
        return;
    }

    const GridMetrics g = gridMetrics();

    const int rowStride  = g.tileHeight + g.gapY;
    const int focusRow   = itemIndex_ / g.columns;
    const int totalRows  = ((int)items_.size() + g.columns - 1) / g.columns;
    const int bodyHeight = logicalH_ - g.originY - kHintBarHeight - 8;

    // Keep the focused row fully on screen, scrolling only as far as needed.
    const int rowTop    = focusRow * rowStride;
    const int rowBottom = rowTop + g.tileHeight + g.gapY;

    float target = gridScrollTargetPx_;
    if ((float)rowTop < target)                 target = (float)rowTop;
    if ((float)rowBottom > target + bodyHeight) target = (float)(rowBottom - bodyHeight);

    // Never scroll past the end of the list, and never above the start.
    const float maxScroll = std::max(0.0f, (float)(totalRows * rowStride - bodyHeight));
    if (target > maxScroll) target = maxScroll;
    if (target < 0.0f)      target = 0.0f;

    gridScrollTargetPx_ = target;
}

void App::updateScroll()
{
    const float delta = gridScrollTargetPx_ - gridScrollPx_;
    if (delta > -0.5f && delta < 0.5f) {
        gridScrollPx_ = gridScrollTargetPx_;
        return;
    }
    // Both targets run at a locked 60Hz, so this needs no frame timing.
    gridScrollPx_ += delta * 0.28f;
}

// ------------------------------------------------------------------ frame

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
// BJ_REPLAY="@settings Down Return F2 wait Escape quit" walks the desktop
// build through a screen and screenshots it, for checking a layout without
// a pad or a person. Key names are SDL's; "wait" holds for a second, "quit"
// ends, "@settings" or "@servers" jumps straight to that screen, and
// "@detail:<id>" opens an item's page.
void App::replayKeys()
{
    static const char* script = std::getenv("BJ_REPLAY");
    static size_t at = 0;
    static Uint32 nextMs = 0;
    if (!script) return;

    const Uint32 now = SDL_GetTicks();
    if (nextMs == 0) nextMs = now + 2000;   // let the first screen settle
    if (now < nextMs) return;

    while (script[at] == ' ') ++at;
    if (!script[at]) { script = nullptr; return; }
    size_t end = at;
    while (script[end] && script[end] != ' ') ++end;
    const std::string word(script + at, end - at);
    at = end;

    nextMs = now + (word == "wait" ? 1000 : 250);
    if (word == "wait") return;
    if (word == "quit") { running_ = false; return; }
    // Straight to a screen, since where the focus starts depends on how
    // the server answered.
    if (word == "@settings") { showSettings(screen_); return; }
    if (word == "@servers")  { showServers(); return; }
    // "@detail:<item id>" opens that item's page, fetched as a tile would.
    if (word.rfind("@detail:", 0) == 0) {
        JfItem item;
        item.id = word.substr(8);
        detailStack_.clear();
        openDetailItem(item);
        return;
    }

    SDL_Event key;
    std::memset(&key, 0, sizeof(key));
    key.type = SDL_KEYDOWN;
    key.key.keysym.sym = SDL_GetKeyFromName(word.c_str());
    if (key.key.keysym.sym == SDLK_UNKNOWN) {
        LOGF("[replay] no key called %s", word.c_str());
        return;
    }
    SDL_PushEvent(&key);
    key.type = SDL_KEYUP;
    SDL_PushEvent(&key);
}
#endif

bool App::frame()
{
    ++frameCount_;
    pumpShelves();

    if (!sidebarDocked_ && !edgeSwipe_) {
        const float want = drawerOpen_ ? (float)sidebarWidth_ : 0.0f;
        drawerPx_ += (want - drawerPx_) * 0.35f;
        if (std::abs(want - drawerPx_) < 1.0f) drawerPx_ = want;
    }

    const bool listening = (screen_ == Screen::Playing && player_ &&
                            player_->audioOnly());
    const bool watching = (screen_ == Screen::Playing && player_ && !listening);

    // Only a film forces an orientation. Repeating the same answer is
    // free: the platform ignores it.
    Platform::SetOrientation(watching ? Platform::Orientation::Landscape
                                      : Platform::Orientation::Free);
    Platform::SetImmersive(watching);
    if (watching != screenHeldAwake_) {
        screenHeldAwake_ = watching;
        if (watching) SDL_DisableScreenSaver();
        else          SDL_EnableScreenSaver();
    }

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    replayKeys();
#endif

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
        // A replay is keys only. A click from whoever is at the desk,
        // landing on a window that just opened under it, is not part of it.
        static const bool replaying = std::getenv("BJ_REPLAY") != nullptr;
        if (replaying && (event.type == SDL_MOUSEBUTTONDOWN ||
                          event.type == SDL_MOUSEBUTTONUP ||
                          event.type == SDL_MOUSEMOTION ||
                          event.type == SDL_MOUSEWHEEL ||
                          event.type == SDL_FINGERDOWN ||
                          event.type == SDL_FINGERUP ||
                          event.type == SDL_FINGERMOTION)) {
            continue;
        }
#endif
        if (event.type == SDL_WINDOWEVENT &&
            (event.window.event == SDL_WINDOWEVENT_MOVED ||
             event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
             event.window.event == SDL_WINDOWEVENT_RESIZED)) {
            const int wasW = logicalW_, wasH = logicalH_;
            updateLayoutSize();
            if (logicalW_ != wasW || logicalH_ != wasH) {
                // Text was rasterized, and posters fetched, for the old size.
                render_.clearTextCache();
                LOGF("[ui] drawing at %dx%d, %s pixels per unit", logicalW_, logicalH_,
         bj::ToString(render_.pixelScale(), 2).c_str());
            }
            rememberWindowSize();
        }

        // Typed text goes into the term directly, with no keyboard drawn.
        if (typingDirect_) {
            if (event.type == SDL_TEXTINPUT) {
                if (textCaret_ > searchTerm_.size()) {
                    textCaret_ = searchTerm_.size();
                }
                searchTerm_.insert(textCaret_, event.text.text);
                textCaret_ += std::strlen(event.text.text);
                if (keyboardFor_ == KeyboardFor::Search) searchTyped(searchTerm_);
                continue;
            }
            if (event.type == SDL_KEYDOWN) {
                const SDL_Keycode key = event.key.keysym.sym;
                if (textCaret_ > searchTerm_.size()) {
                    textCaret_ = searchTerm_.size();
                }
                if (key == SDLK_BACKSPACE) {
                    if (textCaret_ > 0) {
                        const size_t from = Utf8Prev(searchTerm_, textCaret_);
                        searchTerm_.erase(from, textCaret_ - from);
                        textCaret_ = from;
                        if (keyboardFor_ == KeyboardFor::Search) {
                            searchTyped(searchTerm_);
                        }
                    }
                    continue;
                }
                if (key == SDLK_DELETE) {
                    if (textCaret_ < searchTerm_.size()) {
                        const size_t to = Utf8Next(searchTerm_, textCaret_);
                        searchTerm_.erase(textCaret_, to - textCaret_);
                        if (keyboardFor_ == KeyboardFor::Search) {
                            searchTyped(searchTerm_);
                        }
                    }
                    continue;
                }
                if (key == SDLK_LEFT) {
                    textCaret_ = Utf8Prev(searchTerm_, textCaret_);
                    continue;
                }
                if (key == SDLK_RIGHT) {
                    textCaret_ = Utf8Next(searchTerm_, textCaret_);
                    continue;
                }
                if (key == SDLK_HOME || key == SDLK_UP) {
                    textCaret_ = 0;
                    continue;
                }
                if (key == SDLK_END || key == SDLK_DOWN) {
                    textCaret_ = searchTerm_.size();
                    continue;
                }
                if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    commitTextEntry();
                    continue;
                }
                if (key == SDLK_ESCAPE) { cancelTextEntry(); continue; }

#if BJ_HAS_CLIPBOARD
                // SDL does not turn this into text input.
                if (key == SDLK_v &&
                    (event.key.keysym.mod & (KMOD_GUI | KMOD_CTRL))) {
                    char* clip = SDL_GetClipboardText();
                    if (clip) {
                        // A field is one line.
                        for (char* at = clip; *at; ++at) {
                            if (*at == '\n' || *at == '\r') { *at = '\0'; break; }
                        }
                        if (textCaret_ > searchTerm_.size()) {
                            textCaret_ = searchTerm_.size();
                        }
                        searchTerm_.insert(textCaret_, clip);
                        textCaret_ += std::strlen(clip);
                        SDL_free(clip);
                        if (keyboardFor_ == KeyboardFor::Search) {
                            searchTyped(searchTerm_);
                        }
                    }
                    continue;
                }
#endif
            }

            // Every remaining key belongs to the field. Otherwise they
            // reach the pad mapping, where space is accept and wasd are
            // the directions.
            if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) continue;
        }

        // Fullscreen, on the key every other player has it on.
        if (event.type == SDL_KEYDOWN &&
            (event.key.keysym.sym == SDLK_F11 ||
             (event.key.keysym.sym == SDLK_f &&
              (event.key.keysym.mod & (KMOD_GUI | KMOD_CTRL))))) {
            const Uint32 flags = SDL_GetWindowFlags(window_);
            const bool wasFull = (flags & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
            SDL_SetWindowFullscreen(window_,
                                    wasFull ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
            settings_.fullscreen = !wasFull;
            settings_.save();
            continue;
        }

        if (handlePointer(event)) continue;

        // Whatever was last used, not whatever is plugged in.
        if (!kFixedInputScheme) {
            // Android's Back gesture arrives as a key, from a hand that is
            // still on the glass.
            if (event.type == SDL_KEYDOWN &&
                event.key.keysym.sym != SDLK_AC_BACK) {
                useInputScheme(InputScheme::Keyboard);
            } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
                useInputScheme(SchemeForController(
                    SDL_GameControllerFromInstanceID(event.cbutton.which)));
            }
        }

        // Cafe OS hangs if GPU work continues after the display is taken
        // away. SDL sends WILL* and DID* per transition, so act on the
        // change of state and not on each event.
        if (event.type == SDL_APP_WILLENTERBACKGROUND ||
            event.type == SDL_APP_DIDENTERBACKGROUND) {
            if (foreground_) {
                LOGF("[proc] entering background");
                foreground_ = false;
                if (player_ && !player_->audioOnly()) {
                    player_->setVideoWanted(false);
                    if (!Profiles::Current().videoAudioWhenLocked) {
                        player_->setPaused(true);
                    }
                }
            }
            continue;
        }
        if (event.type == SDL_APP_WILLENTERFOREGROUND ||
            event.type == SDL_APP_DIDENTERFOREGROUND) {
            if (!foreground_) {
                LOGF("[proc] back in foreground");
                foreground_ = true;
                if (player_ && !player_->audioOnly()) {
                    player_->setVideoWanted(true);
                }
                // The GPU's textures are gone after a handover.
                art_->clear();
                render_.clearTextCache();
            }
            continue;
        }
        if (event.type == SDL_APP_TERMINATING) {
            LOGF("[proc] terminating");
            running_ = false;
            return false;
        }

        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F1) {
            if (!settings_.diagnostics) {
                toast("Turn on diagnostics in Settings first");
            } else {
                showDebug_ = !showDebug_;
            }
            continue;
        }
        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F2) {
            saveScreenshot();
            continue;
        }
        // A real keyboard still types, where there is one, but the on-screen
        // keyboard is what the console uses. Only a search searches: anything
        // else typed here would reach the server as a query string and land
        // in its access log, passwords included.
        if (event.type == SDL_TEXTINPUT && keyboardOpen_) {
            searchTerm_ += event.text.text;
            textCaret_ = searchTerm_.size();
            if (keyboardFor_ == KeyboardFor::Search) searchTyped(searchTerm_);
            continue;
        }

        if (event.type == SDL_CONTROLLERDEVICEADDED) {
            openController(event.cdevice.which);
            continue;
        }
        if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
            closeController(event.cdevice.which);
            continue;
        }

        // Tracked rather than acted on, so holding it repeats.
        if (event.type == SDL_CONTROLLERBUTTONDOWN ||
            event.type == SDL_CONTROLLERBUTTONUP) {
            const bool down = (event.type == SDL_CONTROLLERBUTTONDOWN);
            Action direction = Action::None;
            switch (event.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_DPAD_UP:    direction = Action::Up; break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  direction = Action::Down; break;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  direction = Action::Left; break;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: direction = Action::Right; break;
                default: break;
            }
            if (direction != Action::None) {
                dpadDirection_ = down ? direction : Action::None;
                continue;
            }
        }

        // A dead zone well above the noise floor: a worn stick drifts.
        if (event.type == SDL_CONTROLLERAXISMOTION) {
            constexpr int kDeadZone = 16000;
            static int axisX = 0, axisY = 0;
            switch (event.caxis.axis) {
                case SDL_CONTROLLER_AXIS_LEFTX:
                case SDL_CONTROLLER_AXIS_RIGHTX: axisX = event.caxis.value; break;
                case SDL_CONTROLLER_AXIS_LEFTY:
                case SDL_CONTROLLER_AXIS_RIGHTY: axisY = event.caxis.value; break;
                default: break;
            }
            if (std::abs(axisX) < kDeadZone && std::abs(axisY) < kDeadZone) {
                stickDirection_ = Action::None;
            } else if (std::abs(axisX) > std::abs(axisY)) {
                stickDirection_ = axisX > 0 ? Action::Right : Action::Left;
            } else {
                stickDirection_ = axisY > 0 ? Action::Down : Action::Up;
            }
            continue;
        }

        // The GamePad's "-" button, which nothing else uses.
        if (event.type == SDL_CONTROLLERBUTTONDOWN &&
            event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
            saveScreenshot();
            continue;
        }
        handleAction(translate(event));
        if (!running_) return false;
    }

    pumpHeldDirection();
    pool_.drainResults();
    handleTransport();
    publishNowPlaying();

    // Keep answering the system's messages, but touch neither the GPU nor
    // the screen.
    if (!foreground_) {
        SDL_Delay(16);
        return running_;
    }

    // Creating a texture synchronizes with the GPU on this renderer, and
    // none of it is needed while a film is on screen.
    const bool film = (screen_ == Screen::Playing && !upNextShown_ &&
                       !(player_ && player_->audioOnly()));
    if (!film) {
        art_->processCompleted(2);
        updateScroll();
    }

    if (screen_ == Screen::Playing) {
        applyPendingSeek();
        updateVideoTexture();

        if (player_ && playPlan_.sources.empty()) {
            JellyfinClient::PlaybackPlan plan = player_->plan();
            if (!plan.sources.empty()) {
                playPlan_ = plan;
                playSourceIndex_ = plan.sourceIndex;
                if (playAudioIndex_ < 0) playAudioIndex_ = plan.audioIndex;
                const bool remembered = pendingTracksSet_ &&
                                        applyRememberedSubtitles(plan);
                pendingTracksSet_ = false;
                // Only adopt the server's subtitle default the first time,
                // so turning subtitles off does not undo itself on a seek.
                if (!remembered &&
                    playSubtitleIndex_ < 0 && subtitleCues_.empty() &&
                    plan.subtitleIndex >= 0) {
                    playSubtitleIndex_ = plan.subtitleIndex;
                    loadSubtitleTrack(plan.subtitleIndex);
                }
            }
        }

        if (player_ && player_->state() == Player::State::Ended &&
            player_->queuedFrames() == 0) {
            handlePlaybackEnded();
        }
        if (upNextShown_ && upNextDeadlineMs_ != 0 &&
            Platform::NowMs() >= upNextDeadlineMs_) {
            playUpNext();
        }

        // So resume works from any client, and a crash loses little.
        const uint64_t now = Platform::NowMs();
        if (player_ && now - lastProgressReportMs_ > 10000) {
            lastProgressReportMs_ = now;
            const double position =
                player_->startOffsetSeconds() + player_->positionSeconds();
            const int64_t ticks = (int64_t)(position * 10000000.0);
            const std::string itemId  = playingItem_.id;
            const std::string session = playPlan_.playSessionId;
            const JellyfinClient::PlayMethod method = currentPlayMethod();
            const bool paused = player_->paused();
            pool_.submit([this, itemId, session, method, ticks, paused] {
                client_.reportPlaybackProgress(itemId, session, method, ticks,
                                               paused);
            });
        }
    }

    if (sheet_ == ServerSheet::SignIn && !quickConnectCode_.empty()) {
        const uint64_t now = Platform::NowMs();
        if (now >= signInDeadlineMs_) {
            quickConnectCode_.clear();
            statusLine_.clear();
            errorLine_  = "That code expired";
        } else if (now >= nextPollMs_) {
            nextPollMs_ = now + kPollIntervalMs;
            pollQuickConnect();
        }
    }

    // Typing stopped long enough ago to be worth asking about.
    if (searchDueMs_ != 0 && Platform::NowMs() >= searchDueMs_) {
        searchDueMs_ = 0;
        runSearch(searchPending_);
    }

    pollRequestQuickConnect();

    const uint64_t drawStart = Platform::NowMs();
    render_.beginFrame();
    draw();
    render_.trimTextCache();

    const uint64_t presentStart = Platform::NowMs();
    statDrawMs_ += (double)(presentStart - drawStart);

    SDL_RenderPresent(sdl_);
    statPresentMs_ = (double)(Platform::NowMs() - presentStart);
    statPresentSumMs_ += statPresentMs_;
    ++statLoops_;

    return running_;
}

// --------------------------------------------------------------- drawing

void App::draw()
{
    // Where a detail page or a finished film goes back to. Taken from what
    // is on screen rather than set at every call site.
    if (screen_ == Screen::Home || screen_ == Screen::Browse) {
        lastList_ = screen_;
    }

    zonesBuilding_.clear();
    zoneClipped_ = false;
    render_.clear(Palette::Background);

    switch (screen_) {
        case Screen::Connecting:   drawConnecting();   break;
        // A panel has no room for a keyboard, so typing takes the screen.
        case Screen::Servers:
            if (textEntryOpen()) {
                drawSearch();
                if (keyboardOpen_) drawKeyboard();
                break;
            }
            drawServers();
            break;
        case Screen::Home:         drawHome();         break;
        case Screen::Settings:     drawSettings();     break;
        case Screen::Profile:      drawProfile();      break;
        case Screen::About:        drawAbout();        break;
        case Screen::Browse:       drawBrowse();       break;
        case Screen::Detail:       drawDetail();       break;
        case Screen::Playing:
            if (player_ && player_->audioOnly()) drawNowPlaying();
            else                                 drawPlayer();
            break;
    }

    if (!sidebarDocked_) drawDrawer();
    drawChrome();
    drawToast();
    if (showDebug_ && settings_.diagnostics) drawDebugOverlay();

    // Later zones sit on top, so a tap tests them first.
    zones_.assign(zonesBuilding_.rbegin(), zonesBuilding_.rend());
}

void App::drawButton(const SDL_Rect& box, const std::string& label,
                     bool primary, bool focused, SDL_Texture* icon)
{
    const bool down = isPressed(box);

    if (down) {
        const SDL_Rect halo = { box.x - 4, box.y - 4, box.w + 8, box.h + 8 };
        Color glow = Palette::Accent;
        glow.a = 90;
        render_.fillRoundedRect(halo, kButtonRadius + 4, glow);
    }

    Color fill = primary ? Palette::Accent : Palette::Panel;
    if (down) fill = primary ? Palette::Text : Palette::PanelHi;

    render_.fillRoundedRect(box, kButtonRadius, fill);
    if (!primary && !down) render_.strokeRect(box, Palette::PanelHi, 2);
    if (focused)           render_.strokeRect(box, Palette::Accent, 3);

    Color ink = primary ? Palette::Text : Palette::TextDim;
    if (down) ink = primary ? Palette::Accent : Palette::Text;

    if (icon) {
        drawIcon(icon, box, ink, true);
        return;
    }
    render_.drawTextClipped(label, box.x + box.w / 2,
                            box.y + (box.h - render_.lineHeight(FontSize::Small)) / 2,
                            box.w - 16, FontSize::Small, ink, Align::Center);
}

// Nothing to teach under touch, and an empty strip is worse than none.
bool App::hintBarShown() const
{
    if (!SchemeIsTouch(inputScheme_)) return true;
    return !(screen_ == Screen::Playing && player_ && player_->audioOnly());
}

// Bare glyphs. The tap targets are still the full squares.
void App::drawTransportButton(const SDL_Rect& box, const char* icon,
                              const std::string& label, bool primary,
                              bool on, int glyph)
{
    // Lit while held, which is the whole of the answer a touch gets.
    Color ink = Palette::TextDim;
    if (isPressed(box)) ink = Palette::Text;
    else if (primary)   ink = Palette::Accent;
    else if (on)        ink = Palette::Accent;

    if (icon && render_.hasUiIconFont()) {
        const SDL_Rect at = { box.x + (box.w - glyph) / 2,
                              box.y + (box.h - glyph) / 2, glyph, glyph };
        render_.drawUiIcon(icon, at, ink);
        return;
    }
    render_.drawTextClipped(label, box.x + box.w / 2,
                            box.y + (box.h - render_.lineHeight(FontSize::Small)) / 2,
                            box.w - 12, FontSize::Small, ink, Align::Center);
}

void App::drawIconFitted(SDL_Texture* icon, const SDL_Rect& box, Uint8 alpha)
{
    if (!icon) return;
    int w = 0, h = 0;
    if (SDL_QueryTexture(icon, nullptr, nullptr, &w, &h) != 0) return;
    if (w <= 0 || h <= 0) return;

    double scale = (double)box.w / (double)w;
    const double byHeight = (double)box.h / (double)h;
    if (byHeight < scale) scale = byHeight;

    const int drawW = (int)(w * scale);
    const int drawH = (int)(h * scale);
    const SDL_Rect at = { box.x + (box.w - drawW) / 2,
                          box.y + (box.h - drawH) / 2, drawW, drawH };
    SDL_SetTextureAlphaMod(icon, alpha);
    SDL_RenderCopy(sdl_, icon, nullptr, &at);
    SDL_SetTextureAlphaMod(icon, 255);
}

bool App::hasPointer() const
{
#if defined(_XBOX)
    // A pad, and on the 360 a remote. Neither aims at anything.
    return false;
#else
    return true;
#endif
}

bool App::isPressed(const SDL_Rect& box) const
{
    return pressed_ && pressedRect_.x == box.x && pressedRect_.y == box.y &&
           pressedRect_.w == box.w && pressedRect_.h == box.h;
}

// On a change rather than every frame: each crosses into Java and redraws
// a notification.
void App::publishNowPlaying()
{
    // Not gated on the player being the page showing: a track carries on
    // while its listener browses.
    const bool music = (player_ && player_->audioOnly());
    const bool film = (screen_ == Screen::Playing && player_ && !music &&
                       Profiles::Current().videoAudioWhenLocked);
    if (!music && !film) {
        if (!publishedTrackId_.empty()) {
            publishedTrackId_.clear();
            Platform::PlaybackStopped();
        }
        return;
    }

    const bool     playing = !player_->paused();
    const uint64_t now     = Platform::NowMs();

    // The cover is usually not on disk yet. Send the track now and again
    // once the picture lands.
    const std::string artId = playingItem_.albumId.empty()
                            ? playingItem_.id : playingItem_.albumId;
    constexpr int kCoverSize = 320;
    std::string cover;
    if (art_) {
        cover = art_->cachedFile(artId, std::string(), kCoverSize, kCoverSize);
        // Asking starts the fetch; the answer is ignored.
        if (cover.empty()) art_->get(artId, std::string(), kCoverSize, kCoverSize);
    }

    const bool newTrack = (publishedTrackId_ != playingItem_.id);
    if (newTrack || (!publishedCover_ && !cover.empty())) {
        publishedTrackId_ = playingItem_.id;
        publishedCover_   = !cover.empty();
        if (newTrack) publishedPlaying_ = !playing;   // force the state below

        const std::string by = music ? playingItem_.albumArtist
                                     : playingItem_.seriesName;
        const std::string on = music ? playingItem_.album : std::string();
        Platform::NowPlaying(playingItem_.name, by, on,
                             (double)playingItem_.runtimeSeconds(), cover);
    }

    // Between jumps the system runs its own clock from the rate.
    if (playing != publishedPlaying_ || now - publishedAtMs_ > 5000) {
        publishedPlaying_ = playing;
        publishedAtMs_    = now;
        Platform::PlaybackState(playing, player_->positionSeconds());
    }
}

// A button pressed somewhere this app is not drawing.
void App::handleTransport()
{
    const double seekTo = Platform::TakeSeekRequest();
    if (seekTo >= 0.0 && player_ && player_->audioOnly()) {
        player_->seekAudio(seekTo);
    }

    const Platform::Transport command = Platform::TakeTransport();
    if (command == Platform::Transport::None) return;
    if (!player_) return;

    switch (command) {
        case Platform::Transport::Play:
            player_->setPaused(false);
            break;
        case Platform::Transport::Pause:
            player_->setPaused(true);
            break;
        case Platform::Transport::Next:
            // A film has no queue beside it, so skipping means nothing.
            if (!player_->audioOnly()) break;
            if (!advanceQueue(1)) { stopPlayback(); screen_ = lastList_; }
            break;
        case Platform::Transport::Previous:
            if (player_->audioOnly()) advanceQueue(-1);
            break;
        case Platform::Transport::Stop:
            stopPlayback();
            screen_ = Screen::Browse;
            break;
        default:
            break;
    }
}

void App::drawSeekFlash()
{
    const uint64_t now = Platform::NowMs();
    if (now >= seekFlashUntilMs_ || seekFlashSide_ == 0) return;

    constexpr uint64_t kFlashMs = 600;
    const uint64_t left = seekFlashUntilMs_ - now;
    Color tint = Palette::Text;
    tint.a = (Uint8)(255 * left / kFlashMs);

    const int side = logicalH_ / 5;
    const int y    = (logicalH_ - side) / 2;
    const int x    = seekFlashSide_ < 0 ? logicalW_ / 6 - side / 2
                                        : logicalW_ - logicalW_ / 6 - side / 2;

    render_.drawChevron({ x, y, side, side }, 6, tint,
                        seekFlashSide_ > 0, 2);

    Color label = Palette::TextDim;
    label.a = tint.a;
    render_.drawText("10 seconds", x + side / 2, y + side + 8,
                     FontSize::Small, label, Align::Center);
}

void App::drawMusicTabs(int y)
{
    const int gap = 8;
    int width = 0;
    for (int i = 0; i < kMusicSectionCount; ++i) {
        width += render_.textWidth(kMusicSections[i], FontSize::Small) + 36 + gap;
    }

    int x = (contentLeft_ + 40 + width < logicalW_ - 20) ? contentLeft_ + 40 : 20;
    const int height = kHintBarHeight - 16;

    for (int i = 0; i < kMusicSectionCount; ++i) {
        const int boxW = render_.textWidth(kMusicSections[i], FontSize::Small) + 36;
        if (x + boxW > logicalW_ - 12) break;

        const SDL_Rect box = { x, y, boxW, height };
        noteZone(box, HitZone::Kind::MusicTab, i);
        drawButton(box, kMusicSections[i], i == musicSection_);
        x += boxW + gap;
    }
}

void App::drawChrome()
{
    if (screen_ == Screen::Playing && !(player_ && player_->audioOnly())) return;

    // Top bar
    render_.fillRect({ 0, 0, logicalW_, kTopBarHeight }, Palette::Panel);
    render_.fillRect({ 0, kTopBarHeight - 2, logicalW_, 2 }, Palette::PanelHi);

    int titleX = 40;
    const bool haveLibrary = (screen_ != Screen::Connecting &&
                              screen_ != Screen::Servers);
    if (!sidebarDocked_ && haveLibrary) {
        const SDL_Rect menu = { 8, 4, kTopBarHeight - 8, kTopBarHeight - 8 };
        noteZone(menu, HitZone::Kind::Menu, 0);
        if (iconMenu_) {
            const Color tint = isPressed(menu) ? Palette::Text
                             : drawerOpen_     ? Palette::Accent
                                               : Palette::TextDim;
            drawIcon(iconMenu_, menu, tint, true, menu.w - 34);
            titleX = menu.x + menu.w + 6;
        }
    }

    // Consoles only: a phone does not wear its codename as a badge.
    const std::string platform = BJ_TITLE_PREFIX;
    if (!platform.empty()) {
        render_.drawText(platform, titleX, 20, FontSize::Title,
                         Palette::Platform);
        titleX += render_.textWidth(platform, FontSize::Title);
    }
    render_.drawText("Butter", titleX, 20, FontSize::Title, Palette::Text);
    titleX += render_.textWidth("Butter", FontSize::Title);
    render_.drawText(" and Jelly", titleX, 20, FontSize::Title, Palette::Accent);

    if (client_.signedIn()) {
        // The profile, not the account: it holds the region and services
        // as well as the servers.
        const Profile& profile = Profiles::Current();
        const std::string who = profile.name.empty() ? client_.userName()
                                                     : profile.name;
        const int wide = render_.textWidth(who, FontSize::Body);
        const SDL_Rect box = { logicalW_ - 40 - wide - 16, 14,
                               wide + 32, kTopBarHeight - 28 };
        noteZone(box, HitZone::Kind::Account, 0);
        if (isPressed(box)) render_.fillRoundedRect(box, 8, Palette::PanelHi);
        render_.drawText(who, logicalW_ - 40, 26, FontSize::Body,
                         Palette::TextDim, Align::Right);
    }

    const int hintY = logicalH_ - kHintBarHeight;
    if (hintBarShown()) {
        render_.fillRect({ 0, hintY, logicalW_, kHintBarHeight }, Palette::Panel);
        render_.fillRect({ 0, hintY, logicalW_, 2 }, Palette::PanelHi);
    }

    const bool touch = SchemeIsTouch(inputScheme_);

    std::string hints;
    switch (screen_) {
        case Screen::Connecting:   hints = errorLine_.empty() ? "" : "$A  Retry"; break;
        case Screen::Servers:
            if (sheet_ != ServerSheet::None) {
                if (touch) break;
                hints = "$A  Choose      $B  Back";
                break;
            }
            if (touch) { hints = "$Y  Look again"; break; }
            hints = savedServers_.empty()
                  ? "$A  Set up a server      $Y  Look again"
                  : "$A  Open      $X  Edit      $Y  Look again";
            break;
        case Screen::Browse:
            if (serverUnreachable() && !sidebarFocused_) {
                if (!touch) hints = "$A  Try again      $X  Servers";
                break;
            }
            if (onSearchScreen()) {
                if (touch) break;
                if (searchOnField_ || searchRows_.empty()) {
                    hints = "$A  Keyboard      $B  Back";
                    break;
                }
                const bool asking =
                    seerr_.configured() &&
                    searchRow_ < (int)searchRows_.size() &&
                    searchRows_[(size_t)searchRow_].kind ==
                        HomeRow::Kind::Requestable;
                hints = asking ? "$A  Request      $Y  Refresh      $B  Back"
                               : "$A  Open      $Y  Refresh      $B  Back";
                break;
            }
            if (touch) {
                if (browseMenuOpen_ || keyboardOpen_ || sidebarFocused_) break;
                if (curKind_ == LevelKind::Tracks) break;
                if (curKind_ == LevelKind::Library) {
                    if (activeSource_ == MediaSource::Seerr) {
                        if (!discoverGenres_.empty()) hints = "$X  Genre";
                    } else if (!curParentId_.empty()) {
                        hints = "$X  Sort and filter";
                    }
                }
                if (!hints.empty()) hints += "      ";
                hints += "$Y  Refresh";
                break;
            }
            if (browseMenuOpen_) {
                hints = "$A  Select      Left/Right  Section      $B  Close";
            } else if (sidebarFocused_) {
                hints = onSearchScreen() ? "$A  Type a search"
                      : activeSource_ == MediaSource::Seerr ? "$A  Open"
                                                            : "$A  Open library";
            } else if (keyboardOpen_) {
                hints = "$A  Type      $Y  Delete      $B  Close keyboard";
            } else if (onSearchScreen() && items_.empty()) {
                hints = "$A  Type a search      " BJ_HINT_UP;
            } else {
                const bool drillable = !items_.empty() &&
                    itemIndex_ < (int)items_.size() &&
                    (items_[itemIndex_].type == "Series" ||
                     items_[itemIndex_].type == "Season");
                if (curKind_ == LevelKind::Tracks) {
                    hints = "$A  Play      $S  Play all      $X  Shuffle"
                            "      $B  Back";
                    break;
                }
                hints  = drillable ? "$A  Open" : "$A  Details";
                hints += drilledIn() ? "      $B  Back" : "      " BJ_HINT_LIBS;
                if (curKind_ == LevelKind::Library) {
                    if (activeSource_ == MediaSource::Seerr) {
                        if (!discoverGenres_.empty()) hints += "      $X  Genre";
                    } else if (!curParentId_.empty()) {
                        hints += "      $X  Sort and filter";
                    }
                }
                hints += "      $Y  Refresh";
            }
            break;
        case Screen::Home:
            if (touch) { if (!sidebarFocused_) hints = "$Y  Refresh"; break; }
            hints = sidebarFocused_ ? "$A  Open"
                                    : "$A  Details      " BJ_HINT_ROOT "      $Y  Refresh";
            break;
        case Screen::Settings:
            if (touch) break;
            if (settingsPage_ != SettingsPage::Main) {
                hints = "$A  Select      $B  Back";
                break;
            }
            if (settingsFrom_ == Screen::Servers) {
                hints = "$A  Select      $B  Servers";
                break;
            }
            hints = sidebarFocused_ ? "$A  Open"
                                    : "$A  Select      " BJ_HINT_UP;
            break;
        case Screen::About:
            hints = touch ? "" : "$B  Back";
            break;
        case Screen::Profile:
            if (touch) break;
            hints = (picker_ != PickerFor::None)
                  ? "$A  Choose      $B  Back"
                  : "$A  Change      $B  Done";
            break;
        case Screen::Detail:
            // The screen itself carries these as buttons under touch.
            if (touch) break;
            if (detailItem_.source == MediaSource::Seerr) {
                hints = detailItem_.requestStatus > 0
                    ? "$B  Back" : "$A  Request      $B  Back";
            } else if (detailItem_.type == "Series") {
                hints = "$A  Episodes      $X  Favorite      $S  Mark watched      $B  Back";
            } else {
                hints = detailItem_.partiallyWatched()
                    ? "$A  Resume      $Y  From the start      $X  Favorite      $S  Mark watched      $B  Back"
                    : "$A  Play      $X  Favorite      $S  Mark watched      $B  Back";
            }
            break;
        case Screen::Playing:
            if (player_ && player_->audioOnly()) {
                if (touch) break;
                hints = (lyrics_.empty() && queue_.size() < 2)
                    ? "$A  Pause      $L/$R  Track      $X  Shuffle"
                      "      $Y  Repeat      $B  Stop"
                    : "$A  Pause      $L/$R  Track      Up/Down  Panel"
                      "      $X  Shuffle      $Y  Repeat      $B  Stop";
                break;
            }
            if (upNextShown_) {
                hints = touch ? "" : "$A  Play now      $B  Not now";
                break;
            }
            hints = playerMenuOpen_
                ? "$A  Select      Left/Right  Section      $B  Close"
                : "$A  Pause      Left/Right  10s      $L/$R  1m      $X  Tracks      $B  Stop";
            break;
    }
    const bool musicTabs = musicOpen_ && haveMusic_ && screen_ == Screen::Browse;
    if (musicTabs) {
        drawMusicTabs(hintY + 8);
        if (!touch) drawHints("$L/$R  Section", 40, hintY + 16);
    } else if (!hints.empty()) {
        drawHints(hints, 40, hintY + 16);
    }

    // On the hint bar rather than over the first row of posters.
    if (screen_ == Screen::Browse && !items_.empty() && !sidebarFocused_) {
        // A "+" where the server's count is not one the viewer can reach.
        const int loaded = (int)items_.size();
        const int total  = pageTotal_ > loaded ? pageTotal_ : loaded;
        const char* more = (pageTotal_ == 0 && pageNext_ > 0) ? "+" : "";

        char counter[80];
        std::snprintf(counter, sizeof(counter), "%d of %d%s%s",
                      itemIndex_ + 1, total, more,
                      pageLoading_ ? "   fetching more" : "");
        render_.drawText(counter, logicalW_ - 40, hintY + 16,
                         FontSize::Small, Palette::TextDim, Align::Right);
    }
}

void App::drawConnecting()
{
    const int cx = logicalW_ / 2;
    render_.drawText(statusLine_, cx, logicalH_ / 2 - 40,
                     FontSize::Title, Palette::Text, Align::Center);
    if (!errorLine_.empty()) {
        render_.drawText(errorLine_, cx, logicalH_ / 2 + 12,
                         FontSize::Body, Palette::Danger, Align::Center);
    }
}

void App::drawCross(const SDL_Rect& box, Color c)
{
    // The font's own: two loops of little squares is a staircase.
    if (render_.hasUiIconFont()) {
        const int side = (box.w < box.h ? box.w : box.h) / 2;
        render_.drawUiIcon(Icon::Close,
                           { box.x + (box.w - side) / 2,
                             box.y + (box.h - side) / 2, side, side }, c);
        return;
    }

    const int side = (box.w < box.h ? box.w : box.h) / 2;
    const int cx   = box.x + box.w / 2;
    const int cy   = box.y + box.h / 2;
    const int arm  = side / 2;
    const int thick = 3;

    for (int i = -arm; i <= arm; ++i) {
        render_.fillRect({ cx + i - thick / 2, cy + i - thick / 2,
                           thick, thick }, c);
        render_.fillRect({ cx + i - thick / 2, cy - i - thick / 2,
                           thick, thick }, c);
    }
}

void App::drawDrawer()
{
    sidebarX_ = (int)drawerPx_ - sidebarWidth_;
    if (drawerPx_ < 1.0f) return;

    const float shown = drawerPx_ / (float)sidebarWidth_;
    Color scrim = Palette::Shadow;
    scrim.a = (Uint8)(scrim.a * (shown > 1.0f ? 1.0f : shown));
    const SDL_Rect over = { 0, kTopBarHeight, logicalW_,
                            logicalH_ - kTopBarHeight };
    render_.fillRect(over, scrim);
    noteZone(over, HitZone::Kind::Scrim, 0);

    drawSidebar();
}

void App::drawSidebar()
{
    render_.fillRect({ sidebarX_, kTopBarHeight, sidebarWidth_,
                       logicalH_ - kTopBarHeight - kHintBarHeight }, Palette::Panel);
    if (!sidebarDocked_) {
        render_.fillRect({ sidebarX_ + sidebarWidth_ - 2, kTopBarHeight, 2,
                           logicalH_ - kTopBarHeight - kHintBarHeight },
                         Palette::PanelHi);
    }

    drawBottomBar();

    const int listTop = kTopBarHeight + 24;
    int listBottom    = logicalH_ - kHintBarHeight - kBottomBarHeight;

    if (player_ && player_->audioOnly() && screen_ != Screen::Playing) {
        listBottom -= kMiniPlayerHeight;
        drawMiniPlayer(listBottom);
    }

    // A first-visible index, not a pixel offset: the entries are a fixed
    // pitch.
    const int rowPitch    = 62;
    const int headingCost = 38;
    // A heading costs a row, and uncounted it clips the last entry.
    int headings = 0;
    for (size_t i = 0; i < sidebar_.size(); ++i) {
        const SidebarEntry::Kind kind = sidebar_[i].kind;
        if (kind != SidebarEntry::Kind::Library &&
            kind != SidebarEntry::Kind::Discover &&
            kind != SidebarEntry::Kind::Requests) continue;
        if (i == 0 || sidebar_[i - 1].kind != kind) ++headings;
    }
    const int usable  = listBottom - listTop - headings * headingCost;
    const int visible = usable / rowPitch;
    sidebarVisibleRows_ = visible;
    if (visible > 0) {
        // Only when the focus is what moved: after a drag the list stays
        // where the finger left it.
        if (!focusAdrift_) {
            if (libraryIndex_ < sidebarScroll_) sidebarScroll_ = libraryIndex_;
            if (libraryIndex_ > sidebarScroll_ + visible - 1) {
                sidebarScroll_ = libraryIndex_ - visible + 1;
            }
        }
        const int maxScroll = (int)sidebar_.size() - visible;
        if (sidebarScroll_ > maxScroll) sidebarScroll_ = maxScroll;
        if (sidebarScroll_ < 0) sidebarScroll_ = 0;
    }

    int y = listTop;

    for (size_t i = (size_t)sidebarScroll_; i < sidebar_.size(); ++i) {
        // A heading wherever the kind changes, so groups read as groups.
        const SidebarEntry::Kind kind = sidebar_[i].kind;
        const bool startsGroup = (i == (size_t)sidebarScroll_) ||
                                 sidebar_[i - 1].kind != kind;
        const char* heading = nullptr;
        if (startsGroup) {
            if      (kind == SidebarEntry::Kind::Library)  heading = "LIBRARIES";
            else if (kind == SidebarEntry::Kind::Discover) heading = "DISCOVER";
            else if (kind == SidebarEntry::Kind::Requests) heading = "REQUESTS";
        }
        if (heading) {
            render_.drawText(heading, sidebarX_ + 32, y + 6, FontSize::Small,
                             Palette::TextDim);
            y += 38;
        }

        const bool selected = ((int)i == libraryIndex_);

        // Stop before the fixed bar rather than drawing behind it.
        if (y + 54 > listBottom) break;

        const SDL_Rect row = { sidebarX_ + 20, y, sidebarWidth_ - 40, 54 };
        noteZone(row, HitZone::Kind::Sidebar, (int)i);

        if (selected) {
            render_.fillRoundedRect(row, 8,
                (sidebarFocused_ && !bottomBarFocused_) ? Palette::Accent
                                                       : Palette::PanelHi);
        }
        const Color label = selected ? Palette::Text : Palette::TextDim;
        render_.drawTextClipped(sidebar_[i].title, sidebarX_ + 38, y + 13,
                                sidebarWidth_ - 76, FontSize::Body, label);
        y += 62;
    }
}

// Missing files are not fatal: the caller falls back to text.
void App::loadIcons()
{
    const std::string dir = Platform::AssetDir() + "/icons/";
    // The size each is drawn at, so it is averaged down once here rather
    // than sampled down every frame.
    const float scale = render_.pixelScale() > 1.0f ? render_.pixelScale() : 1.0f;
    struct { const char* file; SDL_Texture** into; int w; int h; } wanted[] = {
        { "jellyfin.png", &iconJellyfin_, 64,  64 },
        { "seerr.png",    &iconSeerr_,    64,  64 },
        { "tmdb.png",     &iconTmdb_,     220, 32 },
        // No icon font equivalent. The tomato is deliberately not the
        // Rotten Tomatoes mark, which is a trademark.
        { "menu.png",     &iconMenu_,     64,  64 },
        { "tomato.png",   &iconTomato_,   40,  40 },
    };
    for (auto& w : wanted) {
        *w.into = Image::LoadTexture(sdl_, dir + w.file,
                                     (int)(w.w * scale + 0.5f),
                                     (int)(w.h * scale + 0.5f));
        if (!*w.into) LOGV("[ui] no icon %s", w.file);
    }
}

// The gear ships white so this can color it; service marks only fade.
void App::drawIcon(SDL_Texture* icon, const SDL_Rect& box, Color tint,
                   bool recolor, int inset)
{
    if (!icon) return;

    const int side = (box.w < box.h ? box.w : box.h) - inset;
    if (side <= 0) return;
    const SDL_Rect dst = { box.x + (box.w - side) / 2,
                           box.y + (box.h - side) / 2, side, side };

    SDL_SetTextureColorMod(icon, recolor ? tint.r : 255,
                                  recolor ? tint.g : 255,
                                  recolor ? tint.b : 255);
    SDL_SetTextureAlphaMod(icon, tint.a);
    SDL_RenderCopy(sdl_, icon, nullptr, &dst);
    SDL_SetTextureColorMod(icon, 255, 255, 255);
    SDL_SetTextureAlphaMod(icon, 255);
}

// The server the active source is pointed at.
bool App::serverUnreachable() const
{
    return screen_ == Screen::Browse &&
           activeSource_ == MediaSource::Jellyfin &&
           libraries_.empty() && !libraryError_.empty();
}

void App::drawServerUnreachable()
{
    const int left  = contentLeft_ + 40;
    const int width = std::min(logicalW_ - left - 40, 760);
    int y = kTopBarHeight + 40;

    render_.drawText("Can't reach " + activeServerName(), left, y,
                     FontSize::Title, Palette::Text);
    y += render_.lineHeight(FontSize::Title) + 12;
    y += render_.drawTextWrapped(
        "Check that the server is switched on and on the same network, "
        "then try again.",
        left, y, width, FontSize::Body, Palette::TextDim, 3);
    y += 10;
    // What the network said, for whoever is fixing it. Small, because it
    // is rarely worded for anybody else.
    y += render_.drawTextWrapped(libraryError_, left, y, width,
                                 FontSize::Small, Palette::TextDim, 2);
    y += 28;

    const int w = 200, h = 56, gap = 16;
    const SDL_Rect retry   = { left, y, w, h };
    const SDL_Rect servers = { left + w + gap, y, w, h };
    noteZone(retry,   Action::Refresh);
    noteZone(servers, Action::Options);
    drawButton(retry,   "Try again", true);
    drawButton(servers, "Servers",   false);
}

std::string App::activeServerName() const
{
    switch (activeSource_) {
        case MediaSource::Seerr: {
            const std::string url = seerr_.baseUrl();
            return url.empty() ? "Not configured" : HostOf(url);
        }
        case MediaSource::Jellyfin:
        default: {
            const std::string url = client_.serverUrl();
            if (url.empty()) return "Not connected";
            for (const JfSavedServer& saved : savedServers_) {
                if (ProfileHas(saved, url)) return saved.title();
            }
            return HostOf(url);
        }
    }
}

void App::drawMiniPlayer(int top)
{
    const SDL_Rect strip = { sidebarX_, top, sidebarWidth_, kMiniPlayerHeight };
    render_.fillRect(strip, Palette::Panel);
    render_.fillRect({ strip.x, top, sidebarWidth_, 2 }, Palette::PanelHi);
    noteZone(strip, HitZone::Kind::MiniPlayer, 0);

    const int side = kMiniPlayerHeight - 26;
    const SDL_Rect cover = { strip.x + 14, top + 13, side, side };
    render_.fillRoundedRect(cover, 6, Palette::PanelHi);
    const bool ownArt = playingItem_.albumId.empty();
    const std::string artId = ownArt ? playingItem_.id : playingItem_.albumId;
    if (art_) {
        if (SDL_Texture* tex = art_->get(artId,
                                         ownArt ? playingItem_.primaryTag
                                                : std::string(),
                                         side, side)) {
            render_.drawTextureCover(tex, cover);
        }
    }

    // Registered after the strip, so a tap on it is tested first.
    const int toggleSide = 56;
    const SDL_Rect toggle = { strip.x + sidebarWidth_ - 14 - toggleSide,
                              top + (kMiniPlayerHeight - toggleSide) / 2,
                              toggleSide, toggleSide };
    noteZone(toggle, HitZone::Kind::MiniToggle, 0);

    const bool paused = player_->paused();
    const char* glyph = paused ? Icon::Play : Icon::Pause;
    drawTransportButton(toggle, glyph, paused ? "Play" : "Pause", true, false,
                        toggleSide - 22);

    const int textX = cover.x + cover.w + 12;
    const int textW = toggle.x - textX - 10;
    if (textW > 40) {
        render_.drawTextClipped(playingItem_.name, textX, top + 18, textW,
                                FontSize::Body, Palette::Text);
        const std::string by = playingItem_.albumArtist.empty()
                             ? playingItem_.album : playingItem_.albumArtist;
        render_.drawTextClipped(by, textX, top + 48, textW,
                                FontSize::Small, Palette::TextDim);
    }

    const double duration = (double)playingItem_.runtimeSeconds();
    if (duration > 0.0) {
        double at = player_->positionSeconds() / duration;
        if (at < 0.0) at = 0.0;
        if (at > 1.0) at = 1.0;
        const int w = (int)(sidebarWidth_ * at + 0.5);
        if (w > 0) {
            render_.fillRect({ strip.x, top + kMiniPlayerHeight - 3, w, 3 },
                             Palette::Accent);
        }
    }
}

void App::drawServerRow(int y)
{
    const bool selected = bottomBarFocused_ && bottomRow_ == 0;
    const SDL_Rect box  = { sidebarX_ + 12, y + 5, sidebarWidth_ - 24,
                            kServerRowHeight - 8 };
    noteZone(box, HitZone::Kind::Service, -1);

    if (selected) render_.fillRoundedRect(box, 6, Palette::PanelHi);

    SDL_Texture* mark = nullptr;
    switch (activeSource_) {
        case MediaSource::Jellyfin: mark = iconJellyfin_; break;
        case MediaSource::Seerr:    mark = iconSeerr_;    break;
    }

    const SDL_Rect markBox = { box.x + 2, box.y, 30, box.h };
    if (mark) {
        Color tint = { 255, 255, 255, 255 };
        drawIcon(mark, markBox, tint, false);
    }

    const int textX = markBox.x + markBox.w + 8;
    render_.drawTextClipped(activeServerName(), textX,
                            box.y + box.h / 2 - render_.lineHeight(FontSize::Small) / 2,
                            box.w - (textX - box.x) - 10, FontSize::Small,
                            selected ? Palette::Text : Palette::TextDim);
}

// The bar along the bottom of the sidebar: service tabs, then the gear.
void App::drawBottomBar()
{
    const int barY = logicalH_ - kHintBarHeight - kBottomBarHeight;
    render_.fillRect({ sidebarX_, barY, sidebarWidth_, kBottomBarHeight },
                     Palette::Panel);
    render_.fillRect({ sidebarX_, barY, sidebarWidth_, 2 }, Palette::PanelHi);

    drawServerRow(barY);

    const int y = barY + kServerRowHeight;
    const int gap      = 10;
    const int tabsWide = sidebarWidth_ - 40 - kGearWidth - gap;
    const int width    = (tabsWide - gap * (kServiceTabCount - 1)) / kServiceTabCount;
    const int boxY     = y + 8;
    const int boxH     = kTabRowHeight - 16;

    for (int i = 0; i < kServiceTabCount; ++i) {
        const ServiceTab& tab = kServiceTabs[i];
        const bool active   = (tab.source == activeSource_);
        const bool selected = bottomBarFocused_ && bottomRow_ == 1 &&
                              i == bottomTab_;
        const bool usable = (tab.source == MediaSource::Jellyfin)
                          ? client_.signedIn() : seerr_.configured();

        const SDL_Rect box = { sidebarX_ + 20 + i * (width + gap), boxY,
                               width, boxH };
        noteZone(box, HitZone::Kind::Service, i);
        render_.fillRoundedRect(box, 8, active ? Palette::PanelHi : Palette::Panel);

        Uint8 alpha = 255;
        if (!active) alpha = 130;
        if (!usable) alpha = 70;

        SDL_Texture* icon = (tab.source == MediaSource::Jellyfin) ? iconJellyfin_
                                                                  : iconSeerr_;
        if (icon) {
            Color tint = { 255, 255, 255, alpha };
            drawIcon(icon, box, tint, false);
        } else {
            Color color = tab.color;
            color.a = alpha;
            render_.drawText(tab.label, box.x + box.w / 2,
                             box.y + boxH / 2 - render_.lineHeight(FontSize::Small) / 2,
                             FontSize::Small, color, Align::Center);
        }

        if (selected) render_.strokeRect(box, Palette::Accent, 3);
    }

    const SDL_Rect gear = { sidebarX_ + sidebarWidth_ - 20 - kGearWidth, boxY,
                            kGearWidth, boxH };
    noteZone(gear, HitZone::Kind::Service, kServiceTabCount);
    const bool gearSelected = bottomBarFocused_ && bottomRow_ == 1 &&
                              bottomTab_ == kServiceTabCount;
    // Lit while the settings screen is up, not only while the stick is on it.
    const bool gearActive = (screen_ == Screen::Settings);
    render_.fillRoundedRect(gear, 8,
                            (gearSelected || gearActive) ? Palette::PanelHi
                                                         : Palette::Panel);
    {
        Color tint = (gearSelected || gearActive) ? Palette::Text : Palette::TextDim;
        tint.a = (gearSelected || gearActive) ? 255 : 150;
        const SDL_Rect at = { gear.x + 14, gear.y + 8,
                              gear.w - 28, gear.h - 16 };
        render_.drawUiIcon(Icon::Gear, at, tint);
    }
    if (gearSelected) render_.strokeRect(gear, Palette::Accent, 3);
}

// Swapping the glyph font is a file open, so only on a real change.
void App::useInputScheme(InputScheme scheme)
{
    if (scheme == inputScheme_) return;
    inputScheme_ = scheme;
    if (SchemeIsTouch(scheme)) {
        // No glyph font, so the hint bar falls back to words: "Tap", "Back".
        render_.setIconFont("");
        return;
    }
    render_.setIconFont(fontDir_ + "/" + HintFontFile(scheme));
}

namespace {

// The button a hint placeholder stands for.
Action ActionForHintToken(char token)
{
    switch (token) {
        case 'A': return Action::Accept;
        case 'B': return Action::Back;
        case 'X': return Action::Options;
        case 'Y': return Action::Refresh;
        case 'S': return Action::Menu;
        case 'L': return Action::PageUp;
        case 'R': return Action::PageDown;
        default:  return Action::None;
    }
}

}  // namespace

// Anything that will not fit is dropped from the right, where the least
// important actions sit.
void App::drawHintButtons(const std::string& text, int x, int y)
{
    struct Segment { Action action; std::string label; };
    std::vector<Segment> segments;

    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '$' || i + 1 >= text.size()) {
            if (!segments.empty()) segments.back().label += text[i];
            continue;
        }
        const Action action = ActionForHintToken(text[i + 1]);
        if (action == Action::None) {
            if (!segments.empty()) segments.back().label += text[i];
            continue;
        }
        ++i;
        segments.push_back({ action, std::string() });
    }

    const int height = kHintBarHeight - 20;
    const int gap    = 10;
    int cursor = x;

    for (Segment& segment : segments) {
        // Labels carry the padding that separates them from their glyph.
        const size_t first = segment.label.find_first_not_of(' ');
        const size_t last  = segment.label.find_last_not_of(' ');
        if (first == std::string::npos) continue;
        segment.label = segment.label.substr(first, last - first + 1);

        const int boxW = render_.textWidth(segment.label, FontSize::Small) + 36;
        if (cursor + boxW > logicalW_ - 20) break;

        const SDL_Rect box = { cursor, y - 8, boxW, height };
        noteZone(box, segment.action);
        drawButton(box, segment.label, segment.action == Action::Accept);
        cursor += boxW + gap;
    }
}

// Labels in the text face, $ placeholders in the glyph face, words where
// there is no glyph font. Each placeholder opens a tap zone running to the
// next, so the bar doubles as a toolbar under touch.
void App::drawHints(const std::string& text, int x, int y)
{
    const Color c = Palette::TextDim;

    if (SchemeIsTouch(inputScheme_)) {
        drawHintButtons(text, x, y);
        return;
    }

    const bool glyphs = render_.hasIconFont();
    const int lineHeight = render_.lineHeight(FontSize::Small);
    // Against the text line, not its baseline: the glyph box is square.
    const int glyphY = y + (lineHeight - render_.iconHeight()) / 2;

    int cursor = x;
    int zoneStart = x;
    Action zoneAction = Action::None;

    auto closeZone = [&] {
        if (zoneAction == Action::None) return;
        // Taller than the text: a fingertip is wider than a word is high.
        noteZone({ zoneStart, y - 10, cursor - zoneStart, lineHeight + 20 },
                 zoneAction);
        zoneAction = Action::None;
    };

    std::string run;
    auto flush = [&] {
        if (run.empty()) return;
        render_.drawText(run, cursor, y, FontSize::Small, c);
        cursor += render_.textWidth(run, FontSize::Small);
        run.clear();
    };

    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '$' || i + 1 >= text.size()) { run += text[i]; continue; }

        const char token = text[i + 1];
        const Action action = ActionForHintToken(token);
        if (action == Action::None) { run += text[i]; continue; }
        ++i;

        flush();
        closeZone();
        zoneStart  = cursor;
        zoneAction = action;

        if (glyphs) {
            const std::string glyph = HintGlyph(inputScheme_, token);
            render_.drawIcon(glyph, cursor, glyphY, c);
            cursor += render_.iconWidth(glyph);
        } else if (!HintWord(inputScheme_, token).empty()) {
            const std::string word = HintWord(inputScheme_, token);
            render_.drawText(word, cursor, y, FontSize::Small, c);
            cursor += render_.textWidth(word, FontSize::Small);
        }
    }
    flush();
    closeZone();
}

void App::drawTile(const JfItem& item, const SDL_Rect& tile, bool focused)
{
    render_.fillRoundedRect(tile, 6, Palette::Panel);

    // Exactly the box it is drawn into, so the server crops and scales
    // and this is a 1:1 blit.
    SDL_Texture* poster = art_->get(item.id, item.primaryTag, tile.w, tile.h,
                                    item.artUrl);
    if (poster) {
        render_.drawTextureCover(poster, tile);
    } else {
        render_.fillRoundedRect(tile, 6, TintFor(item.id.empty() ? item.name
                                                                 : item.id));
        const std::string mark = InitialsOf(item.name);
        if (!mark.empty()) {
            const int face = tile.h > 150 ? (int)FontSize::Huge
                                          : (int)FontSize::Title;
            const FontSize size = (FontSize)face;
            render_.drawText(mark, tile.x + tile.w / 2,
                             tile.y + (tile.h - render_.lineHeight(size)) / 2,
                             size, Palette::Text, Align::Center);
        }
    }

    // What a request is doing, which is not a thing watch state can say.
    if (item.requestStatus > 0) {
        const char* label = RequestStatusLabel(item.requestStatus);
        if (label[0]) {
            // From the line height, or the text outgrows the pill.
            const int pad = 8;
            const int line = render_.lineHeight(FontSize::Small);
            const int w = render_.textWidth(label, FontSize::Small) + pad * 2;
            const int h = line + 8;
            const SDL_Rect badge = { tile.x + 8, tile.y + tile.h - h - 8, w, h };
            render_.fillRoundedRect(badge, 6,
                item.requestStatus == kRequestAvailable ? Palette::AccentWarm
                                                        : Palette::Accent);
            render_.drawText(label, badge.x + pad, badge.y + (h - line) / 2,
                             FontSize::Small, Palette::Text);
        }
    }

    // A genre tile is a backdrop with no title in it, so the name goes on.
    if (item.type == "Genre") {
        render_.fillRect({ tile.x, tile.y + tile.h / 2 - 20, tile.w, 40 },
                         Palette::Shadow);
        render_.drawTextClipped(item.name, tile.x + tile.w / 2,
                                tile.y + tile.h / 2 - 12, tile.w - 16,
                                FontSize::Body, Palette::Text, Align::Center);
        if (focused) render_.strokeRect(tile, Palette::Accent, 4);
        return;
    }

    if (item.partiallyWatched()) {
        const int barHeight = 5;
        SDL_Rect track = { tile.x, tile.y + tile.h - barHeight, tile.w, barHeight };
        render_.fillRect(track, Palette::Shadow);
        track.w = (int)(tile.w * std::min(1.0, std::max(0.0, item.playedFraction)));
        render_.fillRect(track, Palette::Accent);
    } else if (item.played) {
        const SDL_Rect dot = { tile.x + tile.w - 22, tile.y + 8, 14, 14 };
        render_.fillRoundedRect(dot, 7, Palette::Accent);
    }

    // Top left, so it never lands on the watched dot.
    if (item.isFavorite) {
        const SDL_Rect mark = { tile.x + 8, tile.y + 8, 6, 16 };
        render_.fillRoundedRect(mark, 3, Palette::AccentWarm);
    }

    if (focused) render_.strokeRect(tile, Palette::Accent, 4);
}

int App::homeColumns() const
{
    const int available = logicalW_ - contentLeft_ - 80;
    // Around 200 units a tile, so a bigger window shows more rather than
    // the same four larger.
    int columns = available / 220;
    if (columns < 3) columns = 3;
    if (columns > BJ_MAX_GRID_COLUMNS) columns = BJ_MAX_GRID_COLUMNS;
    return columns;
}

int App::homeRowHeight(size_t row) const
{
    if (row >= homeRows_.size()) return 0;
    const int columns   = homeColumns();
    const int available = logicalW_ - contentLeft_ - 80;
    const int tileWidth = (available - 20 * (columns - 1)) / columns;
    return RowTileHeight(homeRows_[row], tileWidth) + kHomeRowChrome;
}

Shelf& App::shelfFor(int key, const SDL_Rect& rect, float maxOffset)
{
    Shelf& shelf = shelves_[key];
    shelf.rect      = rect;
    shelf.maxOffset = maxOffset < 0.0f ? 0.0f : maxOffset;
    shelf.seen      = frameCount_;
    if (shelf.offset > shelf.maxOffset) shelf.offset = shelf.maxOffset;
    if (shelf.offset < 0.0f)            shelf.offset = 0.0f;
    return shelf;
}

int App::shelfAt(int x, int y) const
{
    for (std::map<int, Shelf>::const_iterator it = shelves_.begin();
         it != shelves_.end(); ++it) {
        // Last frame, not at some point in the past: leaving a screen must
        // not leave its rows catching drags.
        if (it->second.seen + 1 < frameCount_) continue;
        if (it->second.maxOffset <= 0.0f) continue;   // nothing to scroll
        const SDL_Rect& r = it->second.rect;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
            return it->first;
        }
    }
    return -1;
}

// Both targets run at a locked 60Hz, so this needs no frame timing.
void App::pumpShelves()
{
    for (std::map<int, Shelf>::iterator it = shelves_.begin();
         it != shelves_.end(); ++it) {
        Shelf& shelf = it->second;
        // Under the finger, so the finger decides where it is.
        if (pointerDown_ && pointerShelf_ == it->first) continue;
        if (shelf.velocity == 0.0f) continue;

        shelf.offset   += shelf.velocity;
        shelf.velocity *= 0.90f;
        if (std::abs(shelf.velocity) < 0.4f) shelf.velocity = 0.0f;

        if (shelf.offset < 0.0f) {
            shelf.offset = 0.0f;
            shelf.velocity = 0.0f;
        } else if (shelf.offset > shelf.maxOffset) {
            shelf.offset = shelf.maxOffset;
            shelf.velocity = 0.0f;
        }
    }
}

// One tile plus the gap after it, which is how far the row moves per item.
int App::homeTileStride() const
{
    const int columns   = homeColumns();
    const int available = logicalW_ - contentLeft_ - 80;
    const int gap       = 20;
    return (available - gap * (columns - 1)) / columns + gap;
}

int App::homeRowAt(int y) const
{
    int top = kTopBarHeight + 16 - (int)(homeScrollPx_ + 0.5f);
    for (size_t r = 0; r < homeRows_.size(); ++r) {
        const int height = homeRowHeight(r);
        if (y >= top && y < top + height) return (int)r;
        top += height;
    }
    return -1;
}

void App::clampHomeScroll()
{
    const int bodyHeight = logicalH_ - kTopBarHeight - kHintBarHeight - 16;

    int top = 0;
    for (int r = 0; r < homeRow_ && r < (int)homeRows_.size(); ++r) {
        top += homeRowHeight((size_t)r);
    }
    const int height = homeRowHeight((size_t)homeRow_);

    float target = homeScrollTargetPx_;
    if ((float)top < target) target = (float)top;
    if ((float)(top + height) > target + bodyHeight) {
        target = (float)(top + height - bodyHeight);
    }

    int total = 0;
    for (size_t r = 0; r < homeRows_.size(); ++r) total += homeRowHeight(r);
    const float maxScroll = (float)(total > bodyHeight ? total - bodyHeight : 0);
    if (target > maxScroll) target = maxScroll;
    if (target < 0.0f)      target = 0.0f;
    homeScrollTargetPx_ = target;
    homeScrollPx_       = target;
}

// Home and search differ only in the style passed in.
int App::drawShelf(const HomeRow& row, int key, int y, int left,
                   int available, int tileWidth, bool rowFocused,
                   HitZone::Kind zoneKind, const ShelfStyle& style)
{
    const int gap        = 20;
    const int tileHeight = RowTileHeight(row, tileWidth);
    const int rowHeight  = style.headingGap + tileHeight + style.trailing;

    std::string heading = row.title;
    render_.drawText(heading, left, y, style.heading,
                     (rowFocused && !style.dimmed) ? Palette::Text
                                                   : Palette::TextDim);
    if (row.kind != HomeRow::Kind::Plain) {
        const int wide = render_.textWidth(heading, style.heading);
        render_.drawText(bj::ToString((int)row.items.size()),
                         left + wide + 14, y + 6, FontSize::Body,
                         Palette::TextDim);
    }

    const int tileTop = y + style.headingGap;

    // Cut off at the right: a half tile is what says there is more.
    const int stride = tileWidth + gap;
    const float span = (float)((int)row.items.size() * stride - gap);
    const SDL_Rect band = { left, tileTop, available,
                            rowHeight - (tileTop - y) };
    Shelf& shelf = shelfFor(key, band, span - (float)available);
    const int slide = (int)(shelf.offset + 0.5f);

    render_.pushClip(band);
    for (int i = 0; i < (int)row.items.size(); ++i) {
        const SDL_Rect tile = { left + i * stride - slide, tileTop,
                                tileWidth, tileHeight };
        if (tile.x + tileWidth < band.x) continue;
        if (tile.x > band.x + band.w) break;

        const bool focused = rowFocused && i == row.focus;
        drawTile(row.items[(size_t)i], tile, focused && !style.dimmed);

        // A shelf nobody can act on is not a target either.
        if (!style.dimmed) {
            noteZone({ tile.x, tile.y, tile.w, tile.h + style.trailing - 34 },
                     zoneKind, key * 1000 + i);
        }

        if (style.badges) {
            const SDL_Rect badge = { tile.x + tile.w - 34, tile.y + 6, 28, 28 };
            const JfItem& marked = row.items[(size_t)i];

            if (row.kind == HomeRow::Kind::OnService &&
                render_.hasUiIconFont()) {
                render_.fillRoundedRect(badge, 6, Palette::Accent);
                render_.drawUiIcon(Icon::OpenIn,
                                   { badge.x + 5, badge.y + 5, 18, 18 },
                                   Palette::Text);
            } else if (row.kind == HomeRow::Kind::Requestable &&
                       marked.requestStatus == 0 && iconSeerr_ &&
                       seerr_.configured()) {
                // A title already asked for carries the pill instead, so
                // it is not marked twice.
                render_.fillRoundedRect(badge, 6, Palette::Panel);
                drawIconFitted(iconSeerr_, { badge.x + 4, badge.y + 4, 20, 20 });
            }
        }

        // Two lines: one clipped line loses the episode.
        const JfItem& item = row.items[(size_t)i];
        const Color labelColor = (focused && !style.dimmed) ? Palette::Text
                                                            : Palette::TextDim;
        std::string primary = item.name;
        std::string second;
        if (!item.seriesName.empty()) {
            primary = item.seriesName;
            second  = item.name;
        } else if (item.productionYear > 0) {
            second = YearText(item.productionYear);
            const char* kind = (item.source == MediaSource::Seerr)
                             ? MediaKindLabel(item) : "";
            if (kind[0]) second += std::string("   ") + kind;
        }

        render_.drawTextClipped(primary, tile.x, tile.y + tile.h + 8,
                                tileWidth, FontSize::Small, labelColor);
        if (!second.empty()) {
            render_.drawTextClipped(second, tile.x, tile.y + tile.h + 30,
                                    tileWidth, FontSize::Small,
                                    Palette::TextDim);
        }
    }
    render_.popClip();
    return rowHeight;
}

// ------------------------------------------------------------- the profile

void App::configureWatch()
{
    const Profile& profile = Profiles::Current();
    watch_.configure(&seerr_, profile.tmdbKey, profile.region);
}

void App::showProfile(Screen from)
{
    // Whatever the last screen was typing into is not this screen's
    // to draw, and leaving it open put a search field over a profile.
    if (textEntryOpen()) cancelTextEntry();
    profileFrom_      = from;
    screen_           = Screen::Profile;
    profileRow_       = 1;   // 0 is a heading
    profileScrollPx_  = 0.0f;
    picker_           = PickerFor::None;
    focusAdrift_      = false;
    sidebarFocused_   = false;
    bottomBarFocused_ = false;
    drawerOpen_       = false;
    errorLine_.clear();
    configureWatch();
}

std::vector<App::ProfileRow> App::profileRows() const
{
    const Profile& profile = Profiles::Current();
    std::vector<ProfileRow> rows;
    auto add = [&rows](ProfileRow::Kind kind, const std::string& label,
                       const std::string& value, int index) {
        ProfileRow row;
        row.kind  = kind;
        row.label = label;
        row.value = value;
        row.index = index;
        rows.push_back(row);
    };

    add(ProfileRow::Kind::Heading, "YOU", "", 0);
    add(ProfileRow::Kind::Name, "Name",
        profile.name.empty() ? "not set" : profile.name, 0);
    add(ProfileRow::Kind::Region, "Where you are",
        profile.region.empty() ? "not set" : profile.region, 0);

#if BJ_HAS_SERVICES
    add(ProfileRow::Kind::Heading, "WHAT YOU SUBSCRIBE TO", "", 0);
    if (profile.region.empty()) {
        add(ProfileRow::Kind::Note, "",
            "Pick where you are first. Which services carry what is a "
            "different answer in every country.", 0);
    } else {
        if (profile.services.empty()) {
            add(ProfileRow::Kind::Note, "",
                "Nothing yet. What you add here is what a search can say you "
                "already pay for, and it is never guessed at.", 0);
        }
        for (size_t i = 0; i < profile.services.size(); ++i) {
            add(ProfileRow::Kind::Service, profile.services[i].name, "Remove",
                (int)i);
        }
        add(ProfileRow::Kind::AddService, "", "Add a service", 0);
    }

    add(ProfileRow::Kind::Heading, "METADATA", "", 0);
    add(ProfileRow::Kind::Note, "",
        "Butter and Jelly is a Jellyfin client and needs nothing else. A "
        "TMDB key of your own is free and adds where a title is streaming, "
        "including rentals, which a request server does not pass on.", 0);
    add(ProfileRow::Kind::TmdbKey, "TMDB key",
        profile.tmdbKey.empty() ? "not set"
                                : std::string(profile.tmdbKey.size(), '*'), 0);
#endif

    add(ProfileRow::Kind::Heading, "SERVERS", "", 0);
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%lu set up",
                      (unsigned long)profile.servers.size());
        add(ProfileRow::Kind::Servers, "Jellyfin", buf, 0);
    }
    return rows;
}

void App::revealProfileRow()
{
    if (profileRow_ < 0) return;
    if ((size_t)profileRow_ >= profileRowTop_.size()) return;
    if (profileViewHeight_ <= 0) return;

    const float top    = (float)profileRowTop_[(size_t)profileRow_];
    const float bottom = top + (float)profileRowHeight_[(size_t)profileRow_];
    if (top < profileScrollPx_) profileScrollPx_ = top;
    if (bottom > profileScrollPx_ + (float)profileViewHeight_) {
        profileScrollPx_ = bottom - (float)profileViewHeight_;
    }
    if (profileScrollPx_ > profileMaxScrollPx_) {
        profileScrollPx_ = profileMaxScrollPx_;
    }
    if (profileScrollPx_ < 0.0f) profileScrollPx_ = 0.0f;
}

void App::drawProfile()
{
    if (sidebarDocked_ && client_.signedIn()) drawSidebar();

    if (textEntryOpen()) {
        drawSearch();
        if (keyboardOpen_) drawKeyboard();
        return;
    }

    const Profile& profile = Profiles::Current();
    const int left  = (client_.signedIn() ? contentLeft_ : 0) + 48;
    const int width = logicalW_ - left - 48;
    int y = kTopBarHeight + 28;

    render_.drawText(profile.name.empty() ? "Your profile" : profile.name,
                     left, y, FontSize::Title, Palette::Text);
    {
        const int backW = 132;
        const SDL_Rect back = { left + width - backW, y - 4, backW, 46 };
        noteZone(back, Action::Back);
        render_.fillRoundedRect(back, 10, isPressed(back) ? Palette::PanelHi
                                                          : Palette::Panel);
        render_.drawText("Done", back.x + back.w / 2, back.y + 12,
                         FontSize::Body, Palette::TextDim, Align::Center);
    }
    y += 62;

    const std::vector<ProfileRow> rows = profileRows();
    const int count  = (int)rows.size();
    const int bottom = logicalH_ - kHintBarHeight - 12;

    if (profileRow_ >= count) profileRow_ = count - 1;
    if (profileRow_ < 0) profileRow_ = 0;
    if (count > 0 && (rows[(size_t)profileRow_].kind == ProfileRow::Kind::Heading ||
                      rows[(size_t)profileRow_].kind == ProfileRow::Kind::Note)) {
        for (int at = profileRow_; at < count; ++at) {
            if (rows[(size_t)at].kind != ProfileRow::Kind::Heading &&
                rows[(size_t)at].kind != ProfileRow::Kind::Note) {
                profileRow_ = at;
                break;
            }
        }
    }

    const SDL_Rect clip = { left - 8, y, width + 16, bottom - y };
    profileViewHeight_ = clip.h;
    if (profileScrollPx_ > profileMaxScrollPx_) {
        profileScrollPx_ = profileMaxScrollPx_;
    }
    if (profileScrollPx_ < 0.0f) profileScrollPx_ = 0.0f;

    const int origin = y - (int)(profileScrollPx_ + 0.5f);
    y = origin;
    profileRowTop_.assign((size_t)count, 0);
    profileRowHeight_.assign((size_t)count, 0);

    render_.pushClip(clip);
    clipZones(&clip);

    for (int i = 0; i < count; ++i) {
        const ProfileRow& row = rows[(size_t)i];
        const bool focused = (i == profileRow_);
        profileRowTop_[(size_t)i] = y - origin;

        if (row.kind == ProfileRow::Kind::Heading) {
            profileRowHeight_[(size_t)i] = 44;
            if (y + 44 >= clip.y && y <= bottom) {
                render_.drawText(row.label, left, y + 12, FontSize::Small,
                                 Palette::Accent);
                const int wide = render_.textWidth(row.label, FontSize::Small);
                render_.fillRect({ left + wide + 16, y + 22,
                                   width - wide - 16, 1 }, Palette::PanelHi);
            }
            y += 44;
            continue;
        }

        if (row.kind == ProfileRow::Kind::Note) {
            const int used = render_.drawTextWrapped(row.value, left, y + 4,
                                                     width, FontSize::Small,
                                                     Palette::TextDim, 4);
            profileRowHeight_[(size_t)i] = used + 16;
            y += used + 16;
            continue;
        }

        profileRowHeight_[(size_t)i] = 86;
        if (y + 86 < clip.y || y > bottom) { y += 86; continue; }

        const SDL_Rect box = { left, y, width, 74 };
        noteZone(box, HitZone::Kind::ProfileRow, i);
        render_.fillRoundedRect(box, 8, focused ? Palette::PanelHi
                                                : Palette::Panel);
        if (focused) render_.strokeRect(box, Palette::Accent, 3);

        if (row.kind == ProfileRow::Kind::Service) {
            SDL_Texture* logo = nullptr;
            const std::string path =
                (row.index < (int)profile.services.size())
                    ? profile.services[(size_t)row.index].logoPath
                    : std::string();
            if (!path.empty()) {
                logo = art_->get("service" + bj::ToString(
                                     profile.services[(size_t)row.index].id),
                                 "logo", 48, 48,
                                 "https://image.tmdb.org/t/p/w154" + path);
            }
            const SDL_Rect mark = { box.x + 16, box.y + 13, 48, 48 };
            if (logo) drawIconFitted(logo, mark);
            else      render_.fillRoundedRect(mark, 8, Palette::PanelHi);
            render_.drawTextClipped(row.label, mark.x + mark.w + 16, y + 24,
                                    width - 240, FontSize::Body,
                                    focused ? Palette::Text : Palette::TextDim);
            render_.drawText(row.value, box.x + box.w - 24, y + 24,
                             FontSize::Small,
                             focused ? Palette::Danger : Palette::TextDim,
                             Align::Right);
            y += 86;
            continue;
        }

        if (!row.label.empty()) {
            render_.drawText(row.label, box.x + 24, y + 12, FontSize::Body,
                             focused ? Palette::Text : Palette::TextDim);
            render_.drawTextClipped(row.value, box.x + 24, y + 40,
                                    box.w - 220, FontSize::Small,
                                    Palette::TextDim);
        } else {
            render_.drawTextClipped(row.value, box.x + 24, y + 26,
                                    box.w - 60, FontSize::Body,
                                    focused ? Palette::Text : Palette::TextDim);
        }
        y += 86;
    }

    clipZones(nullptr);
    render_.popClip();

    const int content = y - origin;
    profileMaxScrollPx_ = (float)(content > clip.h ? content - clip.h : 0);
    if (profileScrollPx_ > profileMaxScrollPx_) {
        profileScrollPx_ = profileMaxScrollPx_;
    }

    if (picker_ != PickerFor::None) drawPicker();
}


void App::toggleService(const WatchProvider& provider)
{
    const Profile& profile = Profiles::Current();
    int at = -1;
    for (size_t i = 0; i < profile.services.size(); ++i) {
        if (profile.services[i].id == provider.id) { at = (int)i; break; }
    }

    ProfileEdit edit = { nullptr, nullptr, nullptr, nullptr, nullptr };
    WatchService service;
    if (at >= 0) {
        edit.remove = &at;
    } else {
        service.id       = provider.id;
        service.name     = provider.name;
        service.logoPath = provider.logoPath;
        edit.add = &service;
    }
    Profiles::Update(ApplyProfileEdit, &edit);
}

void App::handleProfileAction(Action action)
{
    if (picker_ != PickerFor::None) { handlePickerAction(action); return; }

    const std::vector<ProfileRow> rows = profileRows();
    if (rows.empty()) return;
    if (profileRow_ >= (int)rows.size()) profileRow_ = (int)rows.size() - 1;
    if (profileRow_ < 0) profileRow_ = 0;

    auto steppable = [&rows](int at) {
        const ProfileRow::Kind kind = rows[(size_t)at].kind;
        return kind != ProfileRow::Kind::Heading &&
               kind != ProfileRow::Kind::Note;
    };

    switch (action) {
        case Action::Up:
            for (int at = profileRow_ - 1; at >= 0; --at) {
                if (steppable(at)) { profileRow_ = at; break; }
            }
            revealProfileRow();
            return;
        case Action::Down:
            for (int at = profileRow_ + 1; at < (int)rows.size(); ++at) {
                if (steppable(at)) { profileRow_ = at; break; }
            }
            revealProfileRow();
            return;
        case Action::Back:
            configureWatch();
            screen_ = (profileFrom_ == Screen::Servers) ? Screen::Servers
                                                        : profileFrom_;
            if (screen_ == Screen::Servers) showServers();
            return;
        case Action::Accept:
            break;
        default:
            return;
    }

    const ProfileRow& row = rows[(size_t)profileRow_];
    switch (row.kind) {
        case ProfileRow::Kind::Name:
            beginTextEntry(KeyboardFor::ProfileName, Profiles::Current().name);
            return;
        case ProfileRow::Kind::Region:
            openPicker(PickerFor::Region);
            return;
        case ProfileRow::Kind::AddService:
            openPicker(PickerFor::Service);
            return;
        case ProfileRow::Kind::Service: {
            const int at = row.index;
            ProfileEdit edit = { nullptr, nullptr, nullptr, nullptr, &at };
            Profiles::Update(ApplyProfileEdit, &edit);
            configureWatch();
            return;
        }
        case ProfileRow::Kind::TmdbKey:
            beginTextEntry(KeyboardFor::TmdbKey, Profiles::Current().tmdbKey);
            return;
        case ProfileRow::Kind::Servers:
            showServers();
            return;
        default:
            return;
    }
}

// Too long for a menu: 294 services in the United States, and about as
// many regions.
void App::openPicker(PickerFor what)
{
    picker_          = what;
    pickerRow_       = 0;
    pickerScrollPx_  = 0.0f;
    pickerAll_       = false;
    pickerError_.clear();
    configureWatch();

    if (what == PickerFor::Region && !pickerRegions_.empty()) return;
    if (what == PickerFor::Service && !pickerProviders_.empty()) return;

    if (!watch_.configured() && what == PickerFor::Service) {
        pickerError_ = "Add a TMDB key or a request server first";
        return;
    }

    pickerBusy_ = true;
    pool_.submit([this, what] {
        std::string error;
        std::vector<WatchProvider> providers;
        std::vector<WatchRegion>   regions;
        const bool ok = (what == PickerFor::Region)
                      ? watch_.regions(regions, error)
                      : watch_.providers(providers, error);
        pool_.post([this, what, ok, error, providers, regions] {
            pickerBusy_ = false;
            if (!ok) { pickerError_ = error; return; }
            if (what == PickerFor::Region) pickerRegions_ = regions;
            else                           pickerProviders_ = providers;
        });
    });
}

void App::drawPicker()
{
    const Profile& profile = Profiles::Current();

    render_.fillRect({ 0, 0, logicalW_, logicalH_ }, Palette::Shadow);
    const int panelW = (logicalW_ - 80 > 760) ? 760 : logicalW_ - 80;
    const int panelH = logicalH_ - 96 - kHintBarHeight;
    const SDL_Rect panel = { logicalW_ / 2 - panelW / 2, 48, panelW, panelH };
    render_.fillRoundedRect(panel, 14, Palette::Panel);
    render_.strokeRect(panel, Palette::PanelHi, 2);

    const int left  = panel.x + 32;
    const int width = panel.w - 64;
    int y = panel.y + 28;

    const bool services = (picker_ == PickerFor::Service);
    render_.drawText(services ? "Which services do you pay for?"
                              : "Where are you?",
                     left, y, FontSize::Title, Palette::Text);
    y += 44;
    if (services) {
        render_.drawTextClipped("Ticking one says you can watch what it "
                                "carries. Nothing is assumed.",
                                left, y, width, FontSize::Small,
                                Palette::TextDim);
        y += 32;
    }

    const SDL_Rect close = { panel.x + panel.w - 60, panel.y + 16, 44, 44 };
    noteZone(close, Action::Back);
    drawCross(close, isPressed(close) ? Palette::Danger : Palette::TextDim);

    const int bottom = panel.y + panel.h - 20;

    if (pickerBusy_) {
        const int phase = (int)((Platform::NowMs() / 350) % 4);
        render_.drawText(std::string("Asking") + std::string(phase, '.'),
                         left, y + 20, FontSize::Body, Palette::TextDim);
        return;
    }
    if (!pickerError_.empty()) {
        render_.drawTextWrapped(pickerError_, left, y + 20, width,
                                FontSize::Body, Palette::Danger, 3);
        return;
    }

    // The tail of this list is 118 Amazon channels.
    const int kPopular = 18;
    const int total = services ? (int)pickerProviders_.size()
                               : (int)pickerRegions_.size();
    const int shown = (pickerAll_ || total <= kPopular) ? total : kPopular;
    const int count = shown + ((shown < total) ? 1 : 0);

    if (pickerRow_ >= count) pickerRow_ = count - 1;
    if (pickerRow_ < 0) pickerRow_ = 0;

    const SDL_Rect clip = { panel.x + 8, y, panel.w - 16, bottom - y };
    if (pickerScrollPx_ > pickerMaxScrollPx_) {
        pickerScrollPx_ = pickerMaxScrollPx_;
    }
    if (pickerScrollPx_ < 0.0f) pickerScrollPx_ = 0.0f;

    const int origin = y - (int)(pickerScrollPx_ + 0.5f);
    y = origin;

    render_.pushClip(clip);
    clipZones(&clip);

    for (int i = 0; i < count; ++i) {
        const bool focused = (i == pickerRow_);
        const SDL_Rect box = { left, y, width, 62 };

        if (i >= shown) {
            noteZone(box, HitZone::Kind::PickerRow, -1);
            if (focused) {
                render_.fillRoundedRect(box, 8, Palette::PanelHi);
                render_.strokeRect(box, Palette::Accent, 3);
            }
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Show all %d", total);
            render_.drawText(buf, box.x + 24, y + 18, FontSize::Body,
                             focused ? Palette::Text : Palette::TextDim);
            y += 70;
            continue;
        }

        if (y + 62 < clip.y || y > bottom) { y += 70; continue; }

        noteZone(box, HitZone::Kind::PickerRow, i);
        render_.fillRoundedRect(box, 8, focused ? Palette::PanelHi
                                                : Palette::Background);
        if (focused) render_.strokeRect(box, Palette::Accent, 3);

        std::string label;
        bool ticked = false;
        if (services) {
            const WatchProvider& provider = pickerProviders_[(size_t)i];
            label  = provider.name;
            ticked = profile.subscribesTo(provider.id);
            if (!provider.logoPath.empty()) {
                SDL_Texture* logo =
                    art_->get("service" + bj::ToString(provider.id), "logo",
                              44, 44,
                              "https://image.tmdb.org/t/p/w154" +
                                  provider.logoPath);
                if (logo) {
                    drawIconFitted(logo, { box.x + 14, box.y + 9, 44, 44 });
                }
            }
        } else {
            const WatchRegion& region = pickerRegions_[(size_t)i];
            label  = region.name.empty() ? region.code
                                         : region.name + "  (" + region.code + ")";
            ticked = (profile.region == region.code);
        }

        render_.drawTextClipped(label, box.x + (services ? 70 : 24), y + 18,
                                width - (services ? 130 : 80), FontSize::Body,
                                focused ? Palette::Text : Palette::TextDim);

        const SDL_Rect tick = { box.x + box.w - 48, box.y + 15, 32, 32 };
        render_.strokeRect(tick, ticked ? Palette::Accent : Palette::TextDim, 2);
        if (ticked) {
            render_.fillRoundedRect({ tick.x + 7, tick.y + 7, 18, 18 }, 4,
                                    Palette::Accent);
        }
        y += 70;
    }

    clipZones(nullptr);
    render_.popClip();

    const int content = y - origin;
    pickerMaxScrollPx_ = (float)(content > clip.h ? content - clip.h : 0);
    if (pickerScrollPx_ > pickerMaxScrollPx_) {
        pickerScrollPx_ = pickerMaxScrollPx_;
    }
}

void App::handlePickerAction(Action action)
{
    const bool services = (picker_ == PickerFor::Service);
    const int total = services ? (int)pickerProviders_.size()
                               : (int)pickerRegions_.size();
    const int kPopular = 18;
    const int shown = (pickerAll_ || total <= kPopular) ? total : kPopular;
    const int count = shown + ((shown < total) ? 1 : 0);

    switch (action) {
        case Action::Back:
            picker_ = PickerFor::None;
            configureWatch();
            return;
        case Action::Up:
            if (pickerRow_ > 0) --pickerRow_;
            break;
        case Action::Down:
            if (pickerRow_ + 1 < count) ++pickerRow_;
            break;
        case Action::Accept:
            if (pickerRow_ >= shown) {
                pickerAll_ = true;
                return;
            }
            if (services) {
                if (pickerRow_ < (int)pickerProviders_.size()) {
                    toggleService(pickerProviders_[(size_t)pickerRow_]);
                }
                return;
            }
            if (pickerRow_ < (int)pickerRegions_.size()) {
                const std::string code = pickerRegions_[(size_t)pickerRow_].code;
                ProfileEdit edit = { nullptr, &code, nullptr, nullptr, nullptr };
                Profiles::Update(ApplyProfileEdit, &edit);
                configureWatch();
                // The service list belongs to a region.
                pickerProviders_.clear();
                picker_ = PickerFor::None;
            }
            return;
        default:
            return;
    }

    // Keep the focus on screen.
    const float rowTop = (float)(pickerRow_ * 70);
    if (rowTop < pickerScrollPx_) pickerScrollPx_ = rowTop;
    const float rowBottom = rowTop + 70.0f;
    const float view = (float)(logicalH_ - 96 - kHintBarHeight - 160);
    if (rowBottom > pickerScrollPx_ + view) {
        pickerScrollPx_ = rowBottom - view;
    }
    if (pickerScrollPx_ > pickerMaxScrollPx_) {
        pickerScrollPx_ = pickerMaxScrollPx_;
    }
    if (pickerScrollPx_ < 0.0f) pickerScrollPx_ = 0.0f;
}

void App::drawSearchScreen()
{
    if (sidebarDocked_) drawSidebar();

    const int left      = contentLeft_ + 32;
    const int available = logicalW_ - left - 32;

    // ---- the field ----
    const int fieldY = kTopBarHeight + 24;
    const SDL_Rect field = { left, fieldY, available, 74 };
    const bool onField = searchOnField_ && !sidebarFocused_;
    noteZone(field, HitZone::Kind::TextField, 0);
    render_.fillRoundedRect(field, 10, onField ? Palette::PanelHi
                                               : Palette::Panel);
    if (onField) render_.strokeRect(field, Palette::Accent, 3);

    // The glyph slot is the busy indicator, so nothing moves.
    const SDL_Rect glyph = { field.x + 20, field.y + 21, 32, 32 };
    if (searchRunning_) {
        const int phase = (int)((Platform::NowMs() / 300) % 3);
        for (int i = 0; i < 3; ++i) {
            Color dot = Palette::Accent;
            if (i != phase) dot.a = 100;
            render_.fillRoundedRect({ glyph.x + i * 12, glyph.y + 13, 8, 8 },
                                    4, dot);
        }
    } else if (render_.hasUiIconFont()) {
        render_.drawUiIcon(Icon::Search, glyph, Palette::TextDim);
    }

    const std::string typed = textEntryOpen() ? searchTerm_ : searchAsked_;
    const int textX = field.x + 68;
    if (typed.empty()) {
        render_.drawTextClipped("Search", textX, field.y + 24,
                                available - 100, FontSize::Body,
                                Palette::TextDim);
    } else {
        render_.drawTextClipped(typed, textX, field.y + 24, available - 100,
                                FontSize::Body, Palette::Text);
    }
    if (onField) {
        // Blinks while typing, still when merely focused.
        const bool typing = textEntryOpen();
        const bool lit    = !typing || ((Platform::NowMs() / 500) % 2) == 0;
        const size_t at   = typing ? std::min(textCaret_, typed.size())
                                   : typed.size();
        const int caretX  = textX +
            render_.textWidth(typed.substr(0, at), FontSize::Body) + 2;
        if (lit && caretX < field.x + available - 24) {
            render_.fillRect({ caretX, field.y + 22, 2, 30 },
                             typing ? Palette::Accent : Palette::TextDim);
        }
    }

    // The device's keyboard can be dismissed by its own gesture, leaving
    // the field with nothing typing into it. These are the way out.
    int keysHeight = 0;
    if (typingDirect_) {
        const int w = 150, h = 56, gap = 12;
        const int by = field.y + field.h + 14;
        const SDL_Rect done   = { field.x + field.w - w, by, w, h };
        const SDL_Rect cancel = { done.x - w - gap, by, w, h };
        noteZone(cancel, HitZone::Kind::TextCancel, 0);
        noteZone(done,   HitZone::Kind::TextDone,   0);
        drawButton(cancel, "Cancel", false);
        drawButton(done,   "Done",   true);
        keysHeight = h + 14;
    }

    // ---- the body ----
    const int bodyTop    = field.y + field.h + keysHeight + 24;
    const int bodyBottom = logicalH_ - kHintBarHeight;
    const SDL_Rect clip  = { left - 20, bodyTop, logicalW_ - left + 20,
                             bodyBottom - bodyTop };

    // Whatever did answer stays underneath: it is still true.
    int rowsTop = bodyTop;
    const std::string failed = !searchLibraryError_.empty()
        ? "Could not reach the library"
        : (!searchRequestError_.empty() ? "Could not reach the request server"
                                        : std::string());
    if (!failed.empty()) {
        const SDL_Rect row = { left, bodyTop, available, 74 };
        render_.fillRoundedRect(row, 10, Palette::Panel);
        render_.drawTextClipped(failed, row.x + 24, row.y + 24,
                                available - 200, FontSize::Body,
                                Palette::Danger);
        const SDL_Rect again = { row.x + row.w - 156, row.y + 9, 140, 56 };
        noteZone(again, Action::Refresh);
        drawButton(again, "Try again", false, isPressed(again));
        rowsTop += 98;
    }

    if (searchRows_.empty()) {
        const int cx = left + available / 2;
        if (searchAsked_.empty() && searchPending_.empty()) {
            render_.drawText("Titles and people.", left, rowsTop + 20,
                             FontSize::Body, Palette::TextDim);
        } else if (!searchRunning_ && failed.empty()) {
            // A request needs an id, and nobody found one.
            render_.drawText("Nothing for \"" + searchAsked_ + "\"", cx,
                             rowsTop + 120, FontSize::Body, Palette::TextDim,
                             Align::Center);
            render_.drawText("Check the spelling and try again.", cx,
                             rowsTop + 152, FontSize::Small, Palette::TextDim,
                             Align::Center);
        }
        return;
    }

    const int columns   = homeColumns();
    const int gap       = 20;
    const int tileWidth = (available - gap * (columns - 1)) / columns;

    const Profile& profile = Profiles::Current();
    const bool couldLookFurther = !profile.tmdbKey.empty() ||
                                  seerr_.configured();
    const bool libraryOnly = !searchRunning_ && !couldLookFurther &&
                             searchRows_.size() == 1 &&
                             searchRows_[0].kind == HomeRow::Kind::Library;

    clipZones(&clip);
    render_.pushClip(clip);

    ShelfStyle style;
    style.heading    = FontSize::Title;
    style.headingGap = 44;
    style.badges     = false;

    // The last answer stays up while the next is in flight.
    const bool stale = searchRunning_ && !searchRows_.empty();

    // A pad or keyboard moves focus, not the page, so the page follows the
    // focus once it moves. Back on the field is the top. A wheel or a drag
    // scrolls on its own and is left where it put the page.
    if (searchFollow_) {
        searchFollow_ = false;
        if (searchOnField_) {
            searchScrollPx_ = 0.0f;
        } else if (searchRow_ >= 0 && searchRow_ < (int)searchRows_.size()) {
            int top = 0;
            for (int r = 0; r < searchRow_; ++r) {
                top += RowTileHeight(searchRows_[(size_t)r], tileWidth) +
                       style.headingGap + style.trailing;
            }
            const int height = RowTileHeight(searchRows_[(size_t)searchRow_], tileWidth) +
                               style.headingGap + style.trailing;
            const int body = bodyBottom - rowsTop;
            if ((float)top < searchScrollPx_) searchScrollPx_ = (float)top;
            if ((float)(top + height) > searchScrollPx_ + (float)body) {
                searchScrollPx_ = (float)(top + height - body);
            }
        }
    }

    int y = rowsTop - (int)(searchScrollPx_ + 0.5f);
    for (size_t r = 0; r < searchRows_.size(); ++r) {
        const HomeRow& row = searchRows_[r];
        const int rowHeight = RowTileHeight(row, tileWidth) + style.headingGap +
                              style.trailing;
        if (y + rowHeight < clip.y) { y += rowHeight; continue; }
        if (y > bodyBottom) { y += rowHeight; continue; }

        ShelfStyle rowStyle = style;
        rowStyle.dimmed = (row.kind == HomeRow::Kind::Unavailable) || stale;
        const bool rowFocused = (!sidebarFocused_ && !searchOnField_ &&
                                 (int)r == searchRow_);
        y += drawShelf(row, (int)r, y, left, available, tileWidth, rowFocused,
                       HitZone::Kind::SearchTile, rowStyle);
    }

    if (libraryOnly) {
        y += 8;
        render_.drawText("Only your library. A free TMDB key looks everywhere "
                         "else, and costs nothing.", left, y, FontSize::Small,
                         Palette::TextDim);
        const int wide = render_.textWidth("Only your library. A free TMDB key "
                                           "looks everywhere else, and costs "
                                           "nothing.", FontSize::Small);
        const SDL_Rect chip = { left + wide + 16, y - 12, 170, 42 };
        if (hasPointer()) noteZone(chip, HitZone::Kind::Account, 0);
        render_.fillRoundedRect(chip, 10, isPressed(chip) ? Palette::PanelHi
                                                          : Palette::Panel);
        render_.drawText("Open your profile", chip.x + chip.w / 2, chip.y + 10,
                         FontSize::Small, Palette::TextDim, Align::Center);
        y += 52;
    }

    render_.popClip();
    clipZones(nullptr);

    const int content = y + (int)(searchScrollPx_ + 0.5f) - rowsTop;
    const int body    = bodyBottom - rowsTop;
    searchMaxScrollPx_ = (float)(content > body ? content - body : 0);
    if (searchScrollPx_ > searchMaxScrollPx_) {
        searchScrollPx_ = searchMaxScrollPx_;
    }
}

void App::handleSearchAction(Action action)
{
    if (action == Action::Up || action == Action::Down) searchFollow_ = true;
    if (handleServiceTabs(action)) return;
    if (handleSidebarNav(action, true)) return;

    switch (action) {
        case Action::Accept:
            if (searchOnField_ || searchRows_.empty()) {
                beginTextEntry(KeyboardFor::Search, searchAsked_);
                return;
            }
            break;
        case Action::Up:
            // Up off the top shelf is how the field is reached.
            if (searchOnField_) return;
            if (searchRow_ > 0) --searchRow_;
            else                searchOnField_ = true;
            return;
        case Action::Down:
            if (searchOnField_) {
                if (!searchRows_.empty()) searchOnField_ = false;
                return;
            }
            if (searchRow_ + 1 < (int)searchRows_.size()) ++searchRow_;
            return;
        case Action::Left:
            if (searchOnField_) { sidebarFocused_ = true; return; }
            if (searchRow_ < (int)searchRows_.size()) {
                HomeRow& row = searchRows_[(size_t)searchRow_];
                if (row.focus > 0) --row.focus;
                else sidebarFocused_ = true;
            }
            return;
        case Action::Right:
            if (searchOnField_ || searchRow_ >= (int)searchRows_.size()) return;
            {
                HomeRow& row = searchRows_[(size_t)searchRow_];
                if (row.focus + 1 < (int)row.items.size()) ++row.focus;
            }
            return;
        case Action::Refresh:
            if (!searchAsked_.empty()) runSearch(searchAsked_);
            return;
        case Action::Back:
            sidebarFocused_ = true;
            return;
        default:
            return;
    }

    // Accept, with the focus on a result.
    if (searchRow_ >= (int)searchRows_.size()) return;
    const HomeRow& row = searchRows_[(size_t)searchRow_];
    if (row.focus < 0 || row.focus >= (int)row.items.size()) return;
    const JfItem item = row.items[(size_t)row.focus];
    if (openMusicItem(item, row.items, row.focus)) return;
    detailStack_.clear();
    openDetailItem(item);
}

void App::drawHome()
{
    if (sidebarDocked_) drawSidebar();

    if (homeLoading_) {
        render_.drawText("Loading...", contentLeft_ + 40, kTopBarHeight + 40,
                         FontSize::Body, Palette::TextDim);
        return;
    }
    if (homeRows_.empty()) {
        render_.drawText("Nothing to continue yet", contentLeft_ + 40,
                         kTopBarHeight + 40, FontSize::Body, Palette::TextDim);
        return;
    }

    const int left      = contentLeft_ + 40;
    const int available = logicalW_ - left - 40;
    const int columns   = homeColumns();
    const int gap       = 20;
    const int tileWidth = (available - gap * (columns - 1)) / columns;

    const int bodyTop    = kTopBarHeight + 16;
    const int bodyBottom = logicalH_ - kHintBarHeight;
    // A row at the edge is clipped rather than dropped: half of the next
    // one is how you know it is there.
    const SDL_Rect clip = { left - 20, bodyTop, logicalW_ - left + 20,
                            bodyBottom - bodyTop };
    clipZones(&clip);

    int y = bodyTop - (int)(homeScrollPx_ + 0.5f);
    for (size_t r = 0; r < homeRows_.size(); ++r) {
        const HomeRow& row = homeRows_[r];
        const int rowHeight = RowTileHeight(row, tileWidth) + kHomeRowChrome;
        if (y + rowHeight < bodyTop) { y += rowHeight; continue; }
        if (y > bodyBottom) break;

        const bool rowFocused = (!sidebarFocused_ && (int)r == homeRow_);
        ShelfStyle style;
        y += drawShelf(row, (int)r, y, left, available, tileWidth, rowFocused,
                       HitZone::Kind::HomeTile, style);
    }

    clipZones(nullptr);

    // Scroll bar, so a long discovery page does not feel bottomless.
    int total = 0;
    for (size_t r = 0; r < homeRows_.size(); ++r) total += homeRowHeight(r);
    const int bodyHeight = bodyBottom - bodyTop;
    if (total > bodyHeight) {
        const int trackX = logicalW_ - 22;
        render_.fillRoundedRect({ trackX, bodyTop, 5, bodyHeight }, 2, Palette::Panel);

        const int thumbH = std::max(40, bodyHeight * bodyHeight / total);
        const int travel = bodyHeight - thumbH;
        const int maxScroll = total - bodyHeight;
        const int thumbY = bodyTop +
            (maxScroll > 0 ? (int)(travel * homeScrollPx_ / maxScroll) : 0);
        render_.fillRoundedRect({ trackX, thumbY, 5, thumbH }, 2, Palette::Accent);
    }
}

std::vector<App::SettingsEntry> App::settingsRows() const
{
    std::vector<SettingsEntry> rows;
    auto heading = [&rows](const char* title) {
        rows.push_back({ SettingAction::Heading, title, "", "", false, -1 });
    };

    // The app's settings, not the server's, so it opens signed out too.
    const bool signedIn = client_.signedIn();
    const Profile& profile = Profiles::Current();

    if (settingsPage_ == SettingsPage::Requests) {
        const Settings::RequestSetup setup = settings_.requestSetup;
        const bool automatic = (setup == Settings::RequestSetup::Automatic);
        const bool paired    = (setup == Settings::RequestSetup::Paired);
        const bool manual    = (setup == Settings::RequestSetup::Manual);

        heading("HOW IT CONNECTS");
        rows.push_back({ SettingAction::RequestAlongside, "Automatic",
                         automatic ? requestServerSummary()
                                   : "found beside Jellyfin, same account",
                         "", false, automatic ? 1 : 0 });
        rows.push_back({ SettingAction::RequestPaired, "Same account, my address",
                         paired ? requestServerSummary()
                                : "Seerr behind another name, signed in "
                                  "with the Jellyfin account",
                         "", false, paired ? 1 : 0 });
        rows.push_back({ SettingAction::RequestElsewhere, "Its own account",
                         manual ? requestServerSummary()
                                : "another machine, or a Seerr login of its own",
                         "", false, manual ? 1 : 0 });

        if (paired || manual) {
            heading("DETAILS");
            rows.push_back({ SettingAction::RequestAddress, "Address",
                             seerrFormAddress_.empty() ? "not set" : seerrFormAddress_,
                             "Change", false, -1 });
        }
        if (manual) {
            rows.push_back({ SettingAction::RequestUser, "User name",
                             seerrFormUser_.empty() ? "not set" : seerrFormUser_,
                             "Change", false, -1 });
            rows.push_back({ SettingAction::RequestPassword, "Password",
                             seerrFormPassword_.empty()
                                 ? "not set" : std::string(seerrFormPassword_.size(), '*'),
                             "Change", false, -1 });
        }
        if (paired || manual) {
            // Checked before it is kept, so one row does both.
            rows.push_back({ SettingAction::RequestSave, "Sign in",
                             seerr_.signedIn() ? "signed in as " + seerr_.userName()
                                               : "checks it works, then keeps it",
                             "Sign in", false, -1 });
        }
        return rows;
    }

    if (settingsPage_ == SettingsPage::Playback) {
        heading("VIDEO");
        rows.push_back({ SettingAction::VideoBitrate, "Bitrate",
                         VideoBitrateLabel(profile.videoBitrate),
                         "Change", false, -1 });
        rows.push_back({ SettingAction::Framerate, "Frame rate",
                         FramerateLabel(profile.maxFramerate),
                         "Change", false, -1 });

        heading("AUDIO");
        rows.push_back({ SettingAction::AudioFormat, "Format",
                         AudioFormatLabel(settings_.audioFormat),
                         BJ_AUDIO_AAC ? "Change" : "", false, -1 });
        rows.push_back({ SettingAction::AudioBitrate, "Bitrate",
                         bj::ToString(profile.audioBitrate) + " kbit/s",
                         "Change", false, -1 });
#if BJ_HANDHELD
        SettingsEntry locked = { SettingAction::VideoAudioWhenLocked,
                                 "Keep playing when locked",
                                 profile.videoAudioWhenLocked
                                     ? "a film carries on with the screen off"
                                     : "locking the screen stops a film",
                                 "", false,
                                 profile.videoAudioWhenLocked ? 1 : 0 };
        locked.toggle = true;
        rows.push_back(locked);
#endif

        heading("SHOWS");
        SettingsEntry next = { SettingAction::AutoplayNext, "Play the next episode",
                               profile.autoplayNext
                                   ? "on its own, after a 15 second countdown"
                                   : "only when asked",
                               "", false, profile.autoplayNext ? 1 : 0 };
        next.toggle = true;
        rows.push_back(next);
        return rows;
    }

    std::string serverName = client_.serverUrl();
    if (serverName.rfind("http://", 0) == 0) serverName = serverName.substr(7);

    heading("YOU");
    rows.push_back({ SettingAction::Profile, "Profile",
                     profile.name.empty() ? std::string("region, services, servers")
                                          : profile.name,
                     "Open", false, -1 });

    heading("JELLYFIN");
    rows.push_back({ SettingAction::JellyfinServer, "Server",
                     serverName.empty() ? "none chosen" : serverName,
                     signedIn ? "Switch" : "Choose", false, -1 });
    if (signedIn) {
        rows.push_back({ SettingAction::JellyfinAccount, "Account",
                         client_.userName().empty() ? "not signed in"
                                                    : client_.userName(),
                         (confirmSignOut_ && Platform::NowMs() < confirmUntilMs_)
                             ? "Press A again" : "Sign out", false, -1 });

        // One row for what used to be eight: the mode and its fields only
        // matter to whoever is changing them.
        const char* mode =
            (settings_.requestSetup == Settings::RequestSetup::Automatic) ? "Automatic"
          : (settings_.requestSetup == Settings::RequestSetup::Paired)    ? "Same account"
                                                                          : "Own account";
        rows.push_back({ SettingAction::RequestSetup, "Request server",
                         std::string(mode) + ": " + requestServerSummary(),
                         "Set up", false, -1 });
    }

    heading("PLAYBACK");
    int height = profile.playbackHeight;
    if (kPlaybackMaxHeight > 0 && (height <= 0 || height > kPlaybackMaxHeight)) {
        height = kPlaybackMaxHeight;
    }
    rows.push_back({ SettingAction::Playback, "Quality",
                     QualityLabel(height), "Change", false, -1 });
    rows.push_back({ SettingAction::PlaybackMore, "Bitrate, frame rate and audio",
                     PlaybackSummary(profile, settings_.audioFormat),
                     "Open", false, -1 });
#if BJ_VIDEO_MODES
    rows.push_back({ SettingAction::VideoMode, "Video mode",
                     videoModeLabel(), "Change", false, -1 });
#endif
#if BJ_HAS_SECOND_SCREEN
    rows.push_back({ SettingAction::Display, "Screens",
                     DisplayLabel(settings_.display), "Change", false, -1 });
#endif

    heading("DIAGNOSTICS");
    SettingsEntry log = { SettingAction::Diagnostics, "Debug log",
                          settings_.diagnostics ? "writing to log.txt" : "off",
                          "", false, settings_.diagnostics ? 1 : 0 };
    log.toggle = true;
    rows.push_back(log);
    rows.push_back({ SettingAction::DiagnosticsNote, "",
                     "Records requests, playback decisions and frame timings "
                     "in log.txt on this device. Passwords and tokens are left "
                     "out, and nothing is sent anywhere.", "", true, -1 });

    heading("ABOUT");
    rows.push_back({ SettingAction::About, std::string(kAppTitle),
                     "Version " + std::string(kAppVersion), "Credits", false, -1 });
    return rows;
}

void App::openSettingsPage(SettingsPage page)
{
    if (settingsPage_ == SettingsPage::Main) {
        settingsMainRow_      = settingsRow_;
        settingsMainScrollPx_ = settingsScrollPx_;
    }
    settingsPage_     = page;
    settingsRow_      = 0;
    settingsScrollPx_ = 0.0f;
    focusAdrift_      = false;
    // Lands on the first row that does something, not the heading above it.
    const std::vector<SettingsEntry> rows = settingsRows();
    if (!rows.empty() && rows[0].action == SettingAction::Heading) {
        settingsRow_ = nextSettingsRow(rows, 0, 1);
    }
}

bool App::closeSettingsPage()
{
    if (settingsPage_ == SettingsPage::Main) return false;
    settingsPage_     = SettingsPage::Main;
    settingsRow_      = settingsMainRow_;
    settingsScrollPx_ = settingsMainScrollPx_;
    focusAdrift_      = false;
    return true;
}

const char* App::settingsPageTitle() const
{
    switch (settingsPage_) {
        case SettingsPage::Requests: return "Request server";
        case SettingsPage::Playback: return "Playback";
        case SettingsPage::Main:     break;
    }
    return "Settings";
}

int App::nextSettingsRow(const std::vector<SettingsEntry>& rows,
                         int from, int step) const
{
    for (int at = from + step; at >= 0 && at < (int)rows.size(); at += step) {
        const SettingAction what = rows[(size_t)at].action;
        if (what != SettingAction::Heading &&
            what != SettingAction::DiagnosticsNote) {
            return at;
        }
    }
    return from;
}


void App::drawSettings()
{
    const bool withSidebar = client_.signedIn();
    if (sidebarDocked_ && withSidebar) drawSidebar();

    if (textEntryOpen() && keyboardFor_ != KeyboardFor::Search) {
        drawSearch();
        if (keyboardOpen_) drawKeyboard();
        return;
    }

    const int left  = (withSidebar ? contentLeft_ : 0) + 48;
    const int width = logicalW_ - left - 48;
    int y = kTopBarHeight + 28;

    const bool onPage = (settingsPage_ != SettingsPage::Main);
    render_.drawText(settingsPageTitle(), left, y, FontSize::Title, Palette::Text);

    // A pad has B. A finger or a mouse needs something to press.
    if (onPage || !withSidebar) {
        const int backW = 132;
        const SDL_Rect back = { left + width - backW, y - 4, backW, 46 };
        noteZone(back, Action::Back);
        render_.fillRoundedRect(back, 10, isPressed(back) ? Palette::PanelHi
                                                          : Palette::Panel);
        render_.drawText(onPage ? "Back" : "Servers", back.x + back.w / 2,
                         back.y + 12, FontSize::Body, Palette::TextDim,
                         Align::Center);
    }
    y += 62;

    const std::vector<SettingsEntry> rows = settingsRows();
    const int count = (int)rows.size();
    if (settingsRow_ >= count) settingsRow_ = count - 1;
    if (settingsRow_ < 0) settingsRow_ = 0;

    // By pixels, not by whichever row is chosen.
    const int bottom = logicalH_ - kHintBarHeight - 12;
    const SDL_Rect clip = { left - 8, y, width + 16, bottom - y };
    settingsViewHeight_ = clip.h;

    if (settingsScrollPx_ > settingsMaxScrollPx_) {
        settingsScrollPx_ = settingsMaxScrollPx_;
    }
    if (settingsScrollPx_ < 0.0f) settingsScrollPx_ = 0.0f;

    const int origin = y - (int)(settingsScrollPx_ + 0.5f);
    y = origin;

    settingsRowTop_.assign((size_t)count, 0);
    settingsRowHeight_.assign((size_t)count, 0);

    render_.pushClip(clip);
    clipZones(&clip);

    for (int i = 0; i < count; ++i) {
        settingsRowTop_[(size_t)i] = y - origin;
        // Wrapped text, no box, nothing to select.
        if (rows[(size_t)i].action == SettingAction::DiagnosticsNote) {
            const int noteWidth = width - 56;
            const int used = render_.drawTextWrapped(rows[(size_t)i].value,
                                                     left + 28, y + 4, noteWidth,
                                                     FontSize::Small,
                                                     Palette::TextDim, 4);
            settingsRowHeight_[(size_t)i] = used + 18;
            y += used + 18;
            continue;
        }

        if (rows[(size_t)i].action == SettingAction::Heading) {
            settingsRowHeight_[(size_t)i] = 44;
            // Measured, not drawn: the weakest console pays for every
            // string it lays out.
            if (y + 44 < clip.y || y > bottom) { y += 44; continue; }
            render_.drawText(rows[(size_t)i].label, left, y + 12,
                             FontSize::Small, Palette::Accent);
            const int textWidth = render_.textWidth(rows[(size_t)i].label,
                                                    FontSize::Small);
            render_.fillRect({ left + textWidth + 16, y + 22,
                               width - textWidth - 16, 1 }, Palette::PanelHi);
            y += 44;
            continue;
        }

        settingsRowHeight_[(size_t)i] = 86;
        if (y + 86 < clip.y || y > bottom) { y += 86; continue; }
        const bool focused = (!sidebarFocused_ && i == settingsRow_);

        const int inset = rows[i].indented ? 28 : 0;
        const SDL_Rect box = { left + inset, y, width - inset, 74 };
        noteZone(box, HitZone::Kind::SettingRow, (int)i);
        render_.fillRoundedRect(box, 8, focused ? Palette::PanelHi : Palette::Panel);
        if (focused) render_.strokeRect(box, Palette::Accent, 3);

        const int textX = box.x + 24;
        if (!rows[i].label.empty()) {
            render_.drawText(rows[i].label, textX, y + 12, FontSize::Body,
                             focused ? Palette::Text : Palette::TextDim);
            render_.drawTextClipped(rows[i].value, textX, y + 40, box.w - 220,
                                    FontSize::Small, Palette::TextDim);
        } else {
            // A row that is only its action, centered against the box.
            render_.drawTextClipped(rows[i].value, textX, y + 26, box.w - 220,
                                    FontSize::Small, Palette::TextDim);
        }
        if (rows[i].toggle) {
            // A switch: the knob sits where the setting is.
            const int tw = 48, th = 26;
            const int tx = box.x + box.w - 24 - tw;
            const int ty = y + (74 - th) / 2;
            const bool on = (rows[i].radio == 1);
            // Off is a ring, the same way an unchosen radio is.
            render_.fillRoundedRect({ tx, ty, tw, th }, th / 2,
                                    on ? Palette::Accent
                                       : focused ? Palette::Accent : Palette::TextDim);
            if (!on) {
                render_.fillRoundedRect({ tx + 3, ty + 3, tw - 6, th - 6 },
                                        (th - 6) / 2,
                                        focused ? Palette::PanelHi : Palette::Panel);
            }
            const int knob = th - 10;
            const int kx = on ? tx + tw - 5 - knob : tx + 5;
            render_.fillRoundedRect({ kx, ty + 5, knob, knob }, knob / 2,
                                    on ? Palette::Text : Palette::TextDim);
        } else if (rows[i].radio >= 0) {
            const int size = 24;
            const int rx = box.x + box.w - 24 - size;
            const int ry = y + (74 - size) / 2;
            const Color ring = focused ? Palette::Accent : Palette::TextDim;
            render_.fillRoundedRect({ rx, ry, size, size }, size / 2, ring);
            render_.fillRoundedRect({ rx + 3, ry + 3, size - 6, size - 6 },
                                    (size - 6) / 2,
                                    focused ? Palette::PanelHi : Palette::Panel);
            if (rows[i].radio == 1) {
                render_.fillRoundedRect({ rx + 7, ry + 7, size - 14, size - 14 },
                                        (size - 14) / 2, Palette::Accent);
            }
        } else {
            render_.drawText(rows[i].hint, box.x + box.w - 24, y + 24,
                             FontSize::Small,
                             focused ? Palette::Accent : Palette::TextDim,
                             Align::Right);
        }
        y += 86;
    }

    clipZones(nullptr);
    render_.popClip();

    // Measured, not predicted: the note wraps to the pane's width.
    const int content = y - origin;
    settingsMaxScrollPx_ =
        (float)(content > clip.h ? content - clip.h : 0);
    if (settingsScrollPx_ > settingsMaxScrollPx_) {
        settingsScrollPx_ = settingsMaxScrollPx_;
    }


    if (!seerrCode_.empty()) {
        const SDL_Rect panel = { left, kTopBarHeight + 28, width,
                                 logicalH_ - kTopBarHeight - kHintBarHeight - 60 };
        render_.fillRoundedRect(panel, 12, Palette::Panel);

        const int cx = panel.x + panel.w / 2;
        render_.drawText("Approve this code in Jellyfin", cx, panel.y + 40,
                         FontSize::Body, Palette::TextDim, Align::Center);
        render_.drawText(seerrCode_, cx, panel.y + 90, FontSize::Huge,
                         Palette::Accent, Align::Center);
        render_.drawTextWrapped(
            "Open Jellyfin, go to your user menu and choose Quick Connect. "
            "The request server signs in as the same account, so there is no "
            "key to type.",
            panel.x + 40, panel.y + 190, panel.w - 80, FontSize::Small,
            Palette::TextDim, 3);
    }

    // Addresses are typed the same way wherever they are asked for, so the
    // sheet is not only over the Servers list.
    if (sheet_ != ServerSheet::None) drawSheet();
}

void App::drawAbout()
{
    render_.clear(Palette::Background);

    const int cx = logicalW_ / 2;

    struct Line { const char* text; bool dim; };
    const Line lines[] = {
        // One branch per target: they share no decoder, text backend or
        // network stack.
        { "Built with", true },
#if defined(__WIIU__)
        { "devkitPro and wut  -  toolchain and Cafe OS headers", false },
        { "SDL2 for Wii U  -  windowing, input, audio", false },
        { "mpg123  -  MP3 decoding", false },
        { "SDL_ttf and SDL_image  -  text and artwork", false },
        { "libcurl and Mbed TLS  -  HTTPS", false },
#elif defined(_XENON)
        { "OXDK  -  toolchain, XEX2 and the Xenon ABI", false },
        { "SDL2x360  -  windowing, input, audio", false },
        { "FFmpeg  -  H.264 decoding", false },
        { "minimp3  -  MP3 decoding", false },
        { "stb_truetype and stb_image  -  text and artwork", false },
#elif defined(_XBOX)
        { "OXDK  -  toolchain and the 2003 XDK", false },
        { "RXDK-SDL2x  -  windowing, input, audio", false },
        { "FFmpeg  -  H.264 decoding", false },
        { "minimp3  -  MP3 decoding", false },
        { "stb_truetype and stb_image  -  text and artwork", false },
#elif defined(__ANDROID__)
        { "SDL2  -  windowing, input, audio", false },
        { "MediaCodec  -  H.264, HEVC and audio decoding", false },
        { "stb_truetype and stb_image  -  text and artwork", false },
        { "libcurl and Mbed TLS  -  HTTPS", false },
#else
        { "SDL2  -  windowing, input, audio", false },
        { "FFmpeg  -  H.264, HEVC and audio decoding", false },
        { "SDL_ttf and SDL_image  -  text and artwork", false },
        { "libcurl  -  HTTPS", false },
#endif
        { "cJSON  -  JSON parsing", false },
        { "Noto Sans  -  SIL Open Font License", false },
        { "", true },
        { "With thanks to", true },
#if defined(__WIIU__)
        { "GaryOderNichts  -  wiiu-shaders and FFmpeg-wiiu", false },
        { "decaf-emu  -  latte-assembler", false },
#elif defined(_XENON)
        { "Wolf3s  -  SDL2x360", false },
        { "Sean Barrett  -  the stb libraries", false },
        { "lieff  -  minimp3", false },
        { "The Free60 and libxenon projects", false },
#elif defined(_XBOX)
        { "Team Resurgent  -  RXDK-SDL2x", false },
        { "Sean Barrett  -  the stb libraries", false },
        { "lieff  -  minimp3", false },
        { "The xbdev and XboxDev communities", false },
#elif defined(__ANDROID__)
        { "Sean Barrett  -  the stb libraries", false },
#endif
        { "The Jellyfin project", false },
        { "The Seerr project", false },
        { "Kenney  -  the input prompt glyphs and player icons", false },
        { "Google  -  Material Icons", false },
        { "", true },
        // Owed wherever a request server is set up: the artwork on those
        // pages comes from TMDB's own servers.
        { "This product uses the TMDB API but is not endorsed", true },
        { "or certified by TMDB.", true },
        { "", true },
        { "An unofficial client. Not affiliated with, endorsed by", true },
        { "or supported by the Jellyfin or Seerr projects.", true },
        { "Their names and marks belong to them.", true },
    };

    // The pitch follows what is left, since the screen is as short as 480
    // lines. The margin keeps it out of a TV's overscan.
    const int top    = kTopBarHeight + 12;
    const int margin = kHintBarHeight + 12;
    const int count  = (int)(sizeof(lines) / sizeof(lines[0]));

    const std::string version = std::string("Version ") + kAppVersion +
                                "  -  a Jellyfin client for " + kPlatformArticleName;
    const int titleHeight = render_.lineHeight(FontSize::Huge);
    const int bodyHeight  = render_.lineHeight(FontSize::Body);
    const int smallHeight = render_.lineHeight(FontSize::Small);

    const int headHeight = titleHeight + bodyHeight * 2 + smallHeight * 2 + 24;
    const int forCredits = logicalH_ - top - margin - headHeight;
    int pitch = forCredits / (count > 0 ? count : 1);
    if (pitch > 30) pitch = 30;
    if (pitch < smallHeight) pitch = smallHeight;

    int y = top;
    render_.drawText("Butter and Jelly", cx, y, FontSize::Huge,
                     Palette::Text, Align::Center);
    y += titleHeight + 6;
    render_.drawText(version, cx, y, FontSize::Body, Palette::TextDim,
                     Align::Center);
    y += bodyHeight + 6;
    render_.drawText("Built with love in Cleveland", cx, y, FontSize::Body,
                     Palette::Platform, Align::Center);
    y += bodyHeight + 4;
    render_.drawText("Copyright (C) " BJ_COPYRIGHT_YEAR " Horrible Dev",
                     cx, y, FontSize::Small, Palette::TextDim, Align::Center);
    y += smallHeight + 2;
    render_.drawText("https://horrible.dev", cx, y, FontSize::Small,
                     Palette::AccentWarm, Align::Center);
    y += smallHeight + 12;

    // At 480 lines it does not fit however tight the pitch.
    const int rows = (pitch * count <= forCredits) ? count : (count + 1) / 2;
    const int columnCenters[2] = { rows == count ? cx : logicalW_ / 4,
                                   rows == count ? cx : (logicalW_ * 3) / 4 };

    const int creditsTop = y;
    for (int i = 0; i < count; ++i) {
        if (!lines[i].text[0]) continue;
        const int column = i / rows;
        render_.drawText(lines[i].text, columnCenters[column],
                         creditsTop + (i % rows) * pitch, FontSize::Small,
                         lines[i].dim ? Palette::TextDim : Palette::Text,
                         Align::Center);
    }
}

void App::drawSearch()
{
    const int left = contentLeft_ + 40;
    const SDL_Rect box = { left, kTopBarHeight + 16, logicalW_ - left - 40, 56 };
    render_.fillRoundedRect(box, 8, Palette::Panel);
    render_.strokeRect(box, Palette::Accent, 2);

    const char* empty = "Press A to search";
    if (textEntryOpen()) {
        switch (keyboardFor_) {
            case KeyboardFor::RequestUser:
                empty = "Your Seerr user name"; break;
            case KeyboardFor::RequestPassword:
                empty = "Password"; break;
            case KeyboardFor::SignInUser:
                empty = "Your Jellyfin user name"; break;
            case KeyboardFor::SignInPassword:
                empty = "Password"; break;
            case KeyboardFor::ManualHost:
                empty = "Name or IP address, without the protocol"; break;
            case KeyboardFor::ManualPort:
                empty = "Port, or nothing for the protocol's own"; break;
            case KeyboardFor::ServerLabel:
                empty = "What to call this server"; break;
            case KeyboardFor::ProfileName:
                empty = "What to call you"; break;
            case KeyboardFor::TmdbKey:
                empty = "Your TMDB key"; break;
            case KeyboardFor::Search:
                empty = keyboardOpen_ ? "Pick letters with A" : "Type a search";
                break;
        }
    }
    std::string typed = searchTerm_;
    if (keyboardFor_ == KeyboardFor::RequestPassword ||
        keyboardFor_ == KeyboardFor::SignInPassword) {
        typed.assign(searchTerm_.size(), '*');
    }
    const std::string shown = !typed.empty() ? typed : empty;
    render_.drawTextClipped(shown, box.x + 16, box.y + 14, box.w - 32,
                            FontSize::Body,
                            searchTerm_.empty() ? Palette::TextDim : Palette::Text);

    if (textEntryOpen() && ((Platform::NowMs() / 500) % 2) == 0) {
        const size_t at = std::min(textCaret_, typed.size());
        const int caretX = box.x + 16 +
            render_.textWidth(typed.substr(0, at), FontSize::Body) + 2;
        if (caretX < box.x + box.w - 16) {
            render_.fillRect({ caretX, box.y + 12, 2, 30 }, Palette::Accent);
        }
    }

    // The way out when the device's keyboard is dismissed by its own
    // gesture. Tapping the field brings it back.
    if (!typingDirect_) return;
    noteZone(box, HitZone::Kind::TextField, 0);

    const int w = 150, h = 56, gap = 12;
    const int y = box.y + box.h + 14;
    const SDL_Rect done   = { box.x + box.w - w, y, w, h };
    const SDL_Rect cancel = { done.x - w - gap, y, w, h };
    noteZone(cancel, HitZone::Kind::TextCancel, 0);
    noteZone(done,   HitZone::Kind::TextDone,   0);
    drawButton(cancel, "Cancel", false);
    drawButton(done,   "Done",   true);
}

// Shared with the drawing so the scroll maths and the layout agree.
// Measured rather than assumed: the title wraps to one line or two, and the
// buttons under it are bigger under a finger. A constant here left the list
// drawing over them.
std::vector<SDL_DisplayMode> App::videoModes() const
{
    std::vector<SDL_DisplayMode> out;
    const int count = SDL_GetNumDisplayModes(0);
    for (int i = 0; i < count; ++i) {
        SDL_DisplayMode mode;
        if (SDL_GetDisplayMode(0, i, &mode) != 0) continue;
        if (mode.w <= 0 || mode.h <= 0) continue;
        // The same ceiling main.cpp launches by, so the list never names a
        // mode the next launch would decline to use.
        if (BJ_VIDEO_MODE_MAX_H && mode.h > BJ_VIDEO_MODE_MAX_H) continue;
        bool seen = false;
        for (const SDL_DisplayMode& had : out) {
            if (had.w == mode.w && had.h == mode.h) { seen = true; break; }
        }
        if (!seen) out.push_back(mode);
    }
    return out;
}

std::string App::videoModeLabel() const
{
    // A chosen mode reads back as chosen even before the relaunch that
    // applies it. Otherwise this says what is on screen now, which is the
    // only honest answer to "what mode am I in".
    if (settings_.videoModeW > 0 && settings_.videoModeH > 0) {
        return bj::ToString(settings_.videoModeW) + " x " +
               bj::ToString(settings_.videoModeH);
    }
    int outW = 0, outH = 0;
    SDL_GetRendererOutputSize(sdl_, &outW, &outH);
    if (outW <= 0 || outH <= 0) return "";
    return bj::ToString(outW) + " x " + bj::ToString(outH);
}

int App::trackHeaderHeight()
{
    const int width = logicalW_ - (contentLeft_ + 40) - 40;
    const int cover = width < 620 ? 150 : 210;
    const int textW = width - cover - 24;

    int used = 4;
    used += render_.wrappedHeight(curTitle_, textW, FontSize::Huge, 2);
    used += 4;

    const std::string by = curAlbum_.albumArtist.empty()
                         ? (items_.empty() ? std::string()
                                           : items_.front().albumArtist)
                         : curAlbum_.albumArtist;
    if (!by.empty()) used += 34;
    used += 34;                                       // the track count line
    used += SchemeIsTouch(inputScheme_) ? 64 : 50;    // the row of buttons
    used += 24;

    const int floor = (width < 620 ? kTrackHeaderSize : kTrackHeaderSizeWide);
    return used > floor ? used : floor;
}

int App::drawAlbumHeader(int top, int left, int width)
{
    const std::string backdropId  = curAlbum_.backdropOwner();
    const std::string backdropTag = curAlbum_.backdrop();

    const int cover  = width < 620 ? 150 : 210;
    const int height = trackHeaderHeight() - 16;

    if (!backdropTag.empty() && !backdropId.empty()) {
        const SDL_Rect band = { 0, top - 12, logicalW_, height + 12 };
        const std::string url = client_.imageUrl(backdropId, backdropTag,
                                                 logicalW_, band.h, "Backdrop");
        if (SDL_Texture* tex = art_->get(backdropId, backdropTag,
                                         logicalW_, band.h, url)) {
            render_.pushClip(band);
            render_.drawTextureCover(tex, band);
            // Heavier than a film's: a track list is text all the way down.
            render_.fillGradient(band, Palette::Background, true, 232, 122);
            render_.popClip();
        }

        const std::string logoId  = curAlbum_.logoOwner();
        const std::string logoTag = curAlbum_.logo();
        if (!logoTag.empty() && !logoId.empty() && width > 620) {
            const int logoW = logicalW_ / 4;
            const int logoH = height / 2;
            const std::string logoUrl = client_.imageUrl(logoId, logoTag,
                                                         logoW, logoH, "Logo");
            if (SDL_Texture* logo = art_->get(logoId, logoTag, logoW, logoH,
                                              logoUrl)) {
                int w = 0, h = 0;
                SDL_QueryTexture(logo, nullptr, nullptr, &w, &h);
                if (w > 0 && h > 0) {
                    double scale = (double)logoW / (double)w;
                    const double byHeight = (double)logoH / (double)h;
                    if (byHeight < scale) scale = byHeight;
                    const SDL_Rect at = { logicalW_ - (int)(w * scale) - 60,
                                          top + (height - (int)(h * scale)) / 2,
                                          (int)(w * scale), (int)(h * scale) };
                    SDL_RenderCopy(sdl_, logo, nullptr, &at);
                }
            }
        }
    }

    const SDL_Rect box = { left, top, cover, cover };
    render_.fillRoundedRect(box, 8, Palette::Panel);
    const std::string artId = curAlbum_.id.empty() ? curParentId_ : curAlbum_.id;
    if (SDL_Texture* tex = art_->get(artId, curAlbum_.primaryTag,
                                     cover, cover)) {
        render_.drawTextureCover(tex, box);
    }

    const int textX = left + cover + 24;
    const int textW = width - cover - 24;
    int y = top + 4;

    y += render_.drawTextWrapped(curTitle_, textX, y, textW, FontSize::Huge,
                                 Palette::Text, 2);
    y += 4;

    const std::string by = curAlbum_.albumArtist.empty()
                         ? (items_.empty() ? std::string()
                                           : items_.front().albumArtist)
                         : curAlbum_.albumArtist;
    if (!by.empty()) {
        render_.drawTextClipped(by, textX, y, textW, FontSize::Body,
                                Palette::Text);
        y += 34;
    }

    int seconds = 0;
    for (const JfItem& track : items_) seconds += track.runtimeSeconds();
    std::string summary = bj::ToString((int)items_.size());
    summary += items_.size() == 1 ? " track" : " tracks";
    if (seconds > 0) summary += "   " + RuntimeText(seconds);
    const std::string year = YearText(curAlbum_.productionYear);
    if (!year.empty()) summary += "   " + year;
    if (!curAlbum_.genres.empty()) summary += "   " + curAlbum_.genres;
    render_.drawTextClipped(summary, textX, y, textW, FontSize::Small,
                            Palette::TextDim);
    y += 34;

    // Play, shuffle and favorite, the same circles the film page uses.
    struct Deed { const char* icon; Action action; bool primary; bool lit; };
    const Deed deeds[] = {
        { Icon::Play,    Action::Menu,    true,  false },
        { Icon::Shuffle, Action::Options, false, false },
        { Icon::Heart,   Action::None,    false, curAlbum_.isFavorite },
    };
    const int side = SchemeIsTouch(inputScheme_) ? 64 : 50;
    const int gap  = 14;
    for (int i = 0; i < 3; ++i) {
        if (deeds[i].action == Action::None) continue;   // nothing behind it yet
        const SDL_Rect at = { textX + i * (side + gap), y, side, side };
        if (SchemeIsTouch(inputScheme_)) noteZone(at, deeds[i].action);

        drawTransportButton(at, deeds[i].icon, "", deeds[i].primary,
                            deeds[i].lit, side / 2);
    }

    return trackHeaderHeight();
}

void App::drawTrackList()
{
    const int left  = contentLeft_ + 40;
    const int width = logicalW_ - left - 40;
    const int bodyTop = kTopBarHeight + 24;
    const int bottom  = logicalH_ - kHintBarHeight - 12;

    const SDL_Rect clip = { left - 8, bodyTop, width + 16, bottom - bodyTop };
    clipZones(&clip);

    int top = bodyTop - (int)(gridScrollPx_ + 0.5f);

    // Absent when the list is every song rather than one record.
    const bool oneRecord = drilledIn();
    if (oneRecord) top += drawAlbumHeader(top, left, width);

    const int rowHeight = kTrackRowHeight;

    for (int i = 0; i < (int)items_.size(); ++i) {
        const int y = top + i * rowHeight;
        if (y + rowHeight < bodyTop) continue;
        if (y > bottom) break;

        const JfItem& track = items_[(size_t)i];
        const bool focused = (i == itemIndex_ && !sidebarFocused_);
        const bool playing = (player_ && player_->audioOnly() &&
                              track.id == playingItem_.id);

        const SDL_Rect row = { left, y, width, rowHeight - 6 };
        noteZone(row, HitZone::Kind::Tile, i);
        if (focused) {
            render_.fillRoundedRect(row, 8, Palette::PanelHi);
            render_.strokeRect(row, Palette::Accent, 3);
        }

        const Color title = playing ? Palette::Accent
                          : focused ? Palette::Text : Palette::TextDim;

        // The number, or a mark where the track that is playing sits.
        char number[16];
        if (playing) std::snprintf(number, sizeof(number), ">");
        else if (track.indexNumber > 0) {
            std::snprintf(number, sizeof(number), "%d", track.indexNumber);
        } else {
            std::snprintf(number, sizeof(number), "%d", i + 1);
        }
        render_.drawText(number, left + 40, y + 12, FontSize::Body,
                         playing ? Palette::Accent : Palette::TextDim,
                         Align::Right);

        const int titleX = left + 60;
        const int lengthW = 70;
        // Artist beside the title, not under it: a row is one line high.
        int titleW = width - 60 - lengthW - 24;
        if (!oneRecord && !track.albumArtist.empty()) titleW = titleW * 3 / 5;
        render_.drawTextClipped(track.name, titleX, y + 12, titleW,
                                FontSize::Body, title);
        if (!oneRecord && !track.albumArtist.empty()) {
            render_.drawTextClipped(track.albumArtist, titleX + titleW + 16,
                                    y + 13, width - 60 - titleW - lengthW - 40,
                                    FontSize::Small, Palette::TextDim);
        }

        const int seconds = track.runtimeSeconds();
        if (seconds > 0) {
            char length[16];
            std::snprintf(length, sizeof(length), "%d:%02d",
                          seconds / 60, seconds % 60);
            render_.drawText(length, left + width - 12, y + 14, FontSize::Small,
                             Palette::TextDim, Align::Right);
        }
    }

    clipZones(nullptr);
}

void App::drawBrowse()
{
    if (sidebarDocked_) drawSidebar();

    if (onSearchScreen()) {
        if (keyboardOpen_) { drawSearch(); drawKeyboard(); return; }
        drawSearchScreen();
        return;
    }
    if (serverUnreachable()) { drawServerUnreachable(); return; }

    // ---- grid ----
    if (itemsLoading_) {
        render_.drawText("Loading...", contentLeft_ + 40, kTopBarHeight + 40,
                         FontSize::Body, Palette::TextDim);
        return;
    }
    if (items_.empty()) {
        std::string message;
        Color color = Palette::TextDim;
        if (!errorLine_.empty()) {
            message = errorLine_;
            color  = Palette::Danger;
        } else if (libraries_.empty() && !statusLine_.empty()) {
            // Still asking the server for its libraries. Nothing is known
            // to be empty yet.
            message = "Connecting to " + activeServerName() + "...";
        } else {
            message = "This library is empty";
        }
        render_.drawText(message, contentLeft_ + 40, kTopBarHeight + 40,
                         FontSize::Body, color);
        return;
    }

    if (curKind_ == LevelKind::Tracks) { drawTrackList(); return; }

    const GridMetrics g = gridMetrics();

    // The sidebar already names the library, so this is the path inside it.
    if (!navStack_.empty()) {
        const std::string path = breadcrumb();
        if (!path.empty()) {
            render_.drawTextClipped(path, g.originX, g.originY - 38,
                                    logicalW_ - g.originX - 40,
                                    FontSize::Body, Palette::TextDim);
        }
    }

    const int rowStride  = g.tileHeight + g.gapY;
    const int scroll     = (int)(gridScrollPx_ + 0.5f);
    const int bodyTop    = g.originY;
    const int bodyBottom = logicalH_ - kHintBarHeight - 8;

    // Or a half-scrolled row paints over the top bar.
    const SDL_Rect clip = { g.originX - 12, bodyTop,
                            logicalW_ - g.originX + 12, bodyBottom - bodyTop };
    clipZones(&clip);

    // Draw only the rows the scroll position can actually reveal.
    const int totalRows = ((int)items_.size() + g.columns - 1) / g.columns;
    const int firstRow  = std::max(0, scroll / rowStride);
    const int lastRow   = std::min(totalRows - 1,
                                   (scroll + (bodyBottom - bodyTop)) / rowStride);
    const int firstIndex = firstRow * g.columns;
    const int lastIndex  = std::min((int)items_.size(), (lastRow + 1) * g.columns);

    for (int i = firstIndex; i < lastIndex; ++i) {
        const int col = i % g.columns;
        const int row = i / g.columns;

        const int x  = g.originX + col * (g.tileWidth + g.gapX);
        const int yy = bodyTop + row * rowStride - scroll;
        const SDL_Rect tile = { x, yy, g.tileWidth, g.tileHeight };

        const bool focused = (i == itemIndex_ && !sidebarFocused_);

        drawTile(items_[i], tile, focused);
        // The two label lines below the artwork are part of the target.
        noteZone({ tile.x, tile.y, tile.w, tile.h + 52 },
                 HitZone::Kind::Tile, i);

        const Color labelColor = focused ? Palette::Text : Palette::TextDim;
        std::string primaryLabel = items_[i].name;
        std::string secondLabel;

        if (curKind_ == LevelKind::Episodes) {
            if (items_[i].indexNumber > 0) {
                char prefix[16];
                std::snprintf(prefix, sizeof(prefix), "%d. ", items_[i].indexNumber);
                primaryLabel = std::string(prefix) + items_[i].name;
            }
            secondLabel = RuntimeText(items_[i].runtimeSeconds());
        } else if (!items_[i].albumArtist.empty()) {
            secondLabel = items_[i].albumArtist;
        } else {
            secondLabel = YearText(items_[i].productionYear);
            const char* kind = (activeSource_ == MediaSource::Seerr)
                             ? MediaKindLabel(items_[i]) : "";
            if (kind[0]) {
                secondLabel = secondLabel.empty()
                            ? std::string(kind)
                            : secondLabel + "   " + kind;
            }
        }

        render_.drawTextClipped(primaryLabel, x, yy + g.tileHeight + 10,
                                g.tileWidth, FontSize::Small, labelColor);
        if (!secondLabel.empty()) {
            render_.drawText(secondLabel, x, yy + g.tileHeight + 34,
                             FontSize::Small, Palette::TextDim);
        }
    }

    clipZones(nullptr);

    // Scroll bar, drawn only when the library does not fit on one screen.
    const int bodyHeight = bodyBottom - bodyTop;
    const int contentHeight = totalRows * rowStride;
    if (contentHeight > bodyHeight) {
        const int trackX = logicalW_ - 22;
        render_.fillRoundedRect({ trackX, bodyTop, 5, bodyHeight }, 2, Palette::Panel);

        const int thumbH = std::max(40, bodyHeight * bodyHeight / contentHeight);
        const int travel = bodyHeight - thumbH;
        const int maxScroll = contentHeight - bodyHeight;
        const int thumbY = bodyTop + (maxScroll > 0 ? travel * scroll / maxScroll : 0);
        render_.fillRoundedRect({ trackX, thumbY, 5, thumbH }, 2, Palette::Accent);
    }

    if (browseMenuOpen_) drawBrowseMenu();
}

int App::drawDetailHero(bool stacked)
{
    const std::string backdropId  = detailItem_.backdropOwner();
    const std::string backdropTag = detailItem_.backdrop();
    if (backdropTag.empty() || backdropId.empty()) return 0;

    // A header upright, the background when wide: the same picture doing
    // a different job.
    const int body = logicalH_ - kTopBarHeight;
    int height = body;
    if (stacked) {
        height = (logicalW_ * 9) / 16;
        const int ceiling = (body * 2) / 5;
        if (height > ceiling) height = ceiling;
    }
    if (height < 120) return 0;

    const std::string url = client_.imageUrl(backdropId, backdropTag,
                                             logicalW_, height, "Backdrop");
    SDL_Texture* tex = art_->get(backdropId, backdropTag,
                                 logicalW_, height, url);
    if (!tex) return 0;

    const SDL_Rect box = { 0, kTopBarHeight, logicalW_, height };
    render_.drawTextureCover(tex, box);

    if (stacked) {
        render_.fillGradient(box, Palette::Background, false, 40, 255);
        return height;
    }

    // Sideways instead: heavy under the text, opening up on the right
    // where nothing is written.
    const int solidTo = (logicalW_ * 3) / 5;   // where the text runs out
    render_.fillRect({ 0, box.y, solidTo, height }, ShadeOf(226));
    render_.fillGradient({ solidTo, box.y, logicalW_ - solidTo, height },
                         Palette::Background, true, 226, 76);
    const int foot = height / 6;
    render_.fillGradient({ 0, box.y + height - foot, logicalW_, foot },
                         Palette::Background, false, 0, 90);

    // Only where the hero is a header: as a background it sits behind the
    // poster and the text.
    const std::string logoId  = detailItem_.logoOwner();
    const std::string logoTag = detailItem_.logo();
    if (stacked && !logoTag.empty() && !logoId.empty()) {
        const int logoW = logicalW_ / 3;
        const int logoH = height / 3;
        const std::string logoUrl = client_.imageUrl(logoId, logoTag,
                                                     logoW, logoH, "Logo");
        if (SDL_Texture* logo = art_->get(logoId, logoTag,
                                          logoW, logoH, logoUrl)) {
            int w = 0, h = 0;
            SDL_QueryTexture(logo, nullptr, nullptr, &w, &h);
            if (w > 0 && h > 0) {
                double scale = (double)logoW / (double)w;
                const double byHeight = (double)logoH / (double)h;
                if (byHeight < scale) scale = byHeight;
                const int drawW = (int)(w * scale);
                const int drawH = (int)(h * scale);
                const SDL_Rect at = { (logicalW_ - drawW) / 2,
                                      box.y + (height - drawH) / 2 - height / 10,
                                      drawW, drawH };
                SDL_RenderCopy(sdl_, logo, nullptr, &at);
            }
        }
    }
    return height;
}

static std::string EndsAtText(int runtimeSeconds)
{
    if (runtimeSeconds <= 0) return "";
    std::time_t at = std::time(nullptr) + runtimeSeconds;
    std::tm local;
#if defined(_WIN32) || defined(_XBOX)
    std::tm* got = std::localtime(&at);
    if (!got) return "";
    local = *got;
#else
    if (!localtime_r(&at, &local)) return "";
#endif
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "Ends at %I:%M %p", &local) == 0) return "";
    // Strip the leading zero a 12 hour clock puts on single digit hours.
    std::string out(buf);
    const std::string lead = "Ends at 0";
    if (out.rfind(lead, 0) == 0) out.erase(8, 1);
    return out;
}

void App::drawDetail()
{
    // Stills are 16:9, posters 2:3. A still in a poster box is cropped to
    // nothing recognizable.
    const bool episode = (detailItem_.type == "Episode") ||
                         !detailItem_.seriesName.empty();

    // Stacked where a column would be narrower than 380: at 250 the title
    // clips mid word.
    int margin  = 60;
    int posterW = episode ? 440 : 300;
    const int kColumnMin = 380;
    const bool stacked =
        (logicalW_ - margin * 2 - posterW - 48) < kColumnMin;
    if (stacked) {
        margin  = 40;
        const int room = logicalW_ - margin * 2;
        posterW = episode ? room : (logicalW_ * 2) / 5;
        if (posterW > (episode ? 440 : 300)) posterW = episode ? 440 : 300;
        if (posterW > room) posterW = room;
    }
    const int posterH = episode ? (posterW * 9) / 16 : (posterW * 3) / 2;

    const int heroH = drawDetailHero(stacked);

    // The backdrop stays put; everything else rides the scroll.
    const SDL_Rect bodyClip = { 0, kTopBarHeight, logicalW_,
                                logicalH_ - kTopBarHeight - kHintBarHeight };
    render_.pushClip(bodyClip);
    clipZones(&bodyClip);
    const int scrolled = (int)(detailScrollPx_ + 0.5f);

    int posterY = kTopBarHeight + ((stacked && heroH > 0) ? heroH - posterH / 2
                                                          : 24);
    if (posterY < kTopBarHeight + 16) posterY = kTopBarHeight + 16;
    posterY -= scrolled;

    const int posterX = stacked ? (logicalW_ - posterW) / 2 : margin;
    const SDL_Rect poster = { posterX, posterY, posterW, posterH };
    render_.fillRoundedRect(poster, 8, Palette::Panel);

    SDL_Texture* tex = art_->get(detailItem_.id, detailItem_.primaryTag,
                                 posterW, posterH, detailItem_.artUrl);
    if (tex) render_.drawTextureCover(tex, poster);

    // How far in, under the poster, where it does not compete with the title.
    if (detailItem_.partiallyWatched()) {
        const SDL_Rect track = { poster.x, poster.y + posterH + 14, posterW, 6 };
        render_.fillRoundedRect(track, 3, Palette::PanelHi);
        SDL_Rect filled = track;
        filled.w = (int)(posterW * std::min(1.0, detailItem_.playedFraction));
        if (filled.w > 0) render_.fillRoundedRect(filled, 3, Palette::Accent);
    }

    const int textX = stacked ? margin : margin + posterW + 48;
    const int textW = logicalW_ - textX - margin;
    int y = stacked
          ? poster.y + posterH + (detailItem_.partiallyWatched() ? 40 : 26)
          : kTopBarHeight + 40 - scrolled;

    // A way off the page that does not need a keyboard. It rides the
    // scroll with the title: pinned, it sat on top of the text below it.
    if (hasPointer()) {
        const int side = SchemeIsTouch(inputScheme_) ? 64 : 50;
        const SDL_Rect back = { logicalW_ - margin - side,
                                kTopBarHeight + 20 - scrolled, side, side };
        noteZone(back, Action::Back);
        render_.fillRoundedRect(back, side / 2,
                                isPressed(back) ? Palette::PanelHi
                                                : Palette::Panel);
        drawCross(back, isPressed(back) ? Palette::Text : Palette::TextDim);
    }

    if (!detailItem_.seriesName.empty()) {
        render_.drawTextClipped(detailItem_.seriesName, textX, y, textW,
                                FontSize::Body, Palette::TextDim);
        y += 34;
    }

    y += render_.drawTextWrapped(detailItem_.name, textX, y, textW,
                                 FontSize::Huge, Palette::Text, 2);
    y += 10;

    y += drawFactRow(textX, y, textW) + 14;

    if (detailItem_.source == MediaSource::Seerr) {
        const char* status = RequestStatusLabel(detailItem_.requestStatus);
        if (status[0]) {
            render_.drawText(status, textX, y, FontSize::Body,
                             detailItem_.requestStatus == kRequestAvailable
                                 ? Palette::AccentWarm : Palette::Accent);
            y += 38;
        }
    } else if (detailItem_.partiallyWatched()) {
        const int seconds = detailItem_.resumeSeconds();
        char resume[64];
        if (seconds >= 3600) {
            std::snprintf(resume, sizeof(resume), "Resume from %d:%02d:%02d",
                          seconds / 3600, (seconds / 60) % 60, seconds % 60);
        } else {
            std::snprintf(resume, sizeof(resume), "Resume from %d:%02d",
                          seconds / 60, seconds % 60);
        }
        render_.drawText(resume, textX, y, FontSize::Body, Palette::Accent);
        y += 38;
    }

#if BJ_HAS_SERVICES
    // Above the actions on purpose: where it is streaming now is the
    // honest answer, and the request is the fallback under it.
    {
        const int used = drawWhereToWatch(textX, y, textW);
        if (used > 0) y += used + 10;
    }
#endif
    y += drawDetailActions(textX, y, textW) + 22;

    if (!detailItem_.tagline.empty()) {
        y += render_.drawTextWrapped(detailItem_.tagline, textX, y, textW,
                                     FontSize::Body, Palette::Text, 2);
        y += 12;
    }

    // Measured first, so the blurb can be given whatever is left.
    std::string directors, writers, cast;
    int castCount = 0;
    for (const JfPerson& person : detailItem_.people) {
        if (person.type == "Director") {
            if (!directors.empty()) directors += ", ";
            directors += person.name;
        } else if (person.type == "Writer") {
            if (!writers.empty()) writers += ", ";
            writers += person.name;
        } else if (person.type == "Actor" && castCount < 6) {
            if (!cast.empty()) cast += ", ";
            cast += person.name;
            ++castCount;
        }
    }

    struct Row { const char* label; std::string value; };
    Row rows[7];
    int rowCount = 0;
    if (!directors.empty())          rows[rowCount++] = { "Director", directors };
    if (!writers.empty())            rows[rowCount++] = { "Writers",  writers };
    if (!cast.empty())               rows[rowCount++] = { "Cast",     cast };
    if (!detailItem_.studios.empty())rows[rowCount++] = { "Studios",  detailItem_.studios };
    if (!detailItem_.genres.empty()) rows[rowCount++] = { "Genres",   detailItem_.genres };
    if (!detailItem_.chapters.empty()) {
        rows[rowCount++] = { "Chapters",
                             bj::ToString((int)detailItem_.chapters.size()) };
    }

    std::string links;
    for (const JfLink& link : detailItem_.links) {
        if (!links.empty()) links += ", ";
        links += link.name;
    }

    if (!detailItem_.overview.empty()) {
        y += render_.drawTextWrapped(detailItem_.overview, textX, y, textW,
                                     FontSize::Body, Palette::TextDim, 24);
        y += 14;
    }

    // Named, not linked: most of these machines have no browser. A row of
    // the table like the rest, so its value lines up with theirs.
    if (!links.empty()) {
        for (int i = rowCount; i > 0; --i) rows[i] = rows[i - 1];
        rows[0] = { "Listed on", links };
        ++rowCount;
    }

    // The value column starts after the widest label, measured, since the
    // fonts differ from one machine to the next.
    int labelW = 0;
    for (int i = 0; i < rowCount; ++i) {
        labelW = std::max(labelW, render_.textWidth(rows[i].label, FontSize::Small));
    }
    const int valueX = textX + labelW + 20;
    for (int i = 0; i < rowCount; ++i) {
        render_.drawText(rows[i].label, textX, y, FontSize::Small,
                         Palette::TextDim);
        render_.drawTextClipped(rows[i].value, valueX, y, textX + textW - valueX,
                                FontSize::Small, Palette::Text);
        y += 28;
    }

    const int posterBottom = poster.y + posterH + 20;
    if (y < posterBottom) y = posterBottom;
    y += 18;

    y = drawCastShelf(y);
    y = drawSimilarShelf(y);

    render_.popClip();
    clipZones(nullptr);

    // Measured as it drew, which is what the scroll is clamped against.
    detailHeight_ = y + scrolled - kTopBarHeight;
    clampDetailScroll();
}

int App::drawFactRow(int x, int y, int width)
{
    struct Fact {
        const char* icon = nullptr;
        Color       tint = Palette::TextDim;
        std::string text;
        bool        chip = false;
    };
    Fact facts[8];
    int count = 0;

    auto plain = [&](const std::string& text) {
        if (!text.empty() && count < 8) {
            facts[count].icon = nullptr;
            facts[count].tint = Palette::TextDim;
            facts[count].text = text;
            facts[count].chip = false;
            ++count;
        }
    };

    if (detailItem_.parentIndex > 0 && detailItem_.indexNumber > 0) {
        char code[16];
        std::snprintf(code, sizeof(code), "S%02dE%02d",
                      detailItem_.parentIndex, detailItem_.indexNumber);
        plain(code);
    }

    // A series ran between two years; everything else happened in one.
    std::string years = YearText(detailItem_.productionYear);
    if (detailItem_.type == "Series" && !years.empty()) {
        const std::string ended = detailItem_.endDate.size() >= 4
                                ? detailItem_.endDate.substr(0, 4) : "";
        if (!ended.empty() && ended != years) years += " - " + ended;
        else if (detailItem_.status == "Continuing") years += " -";
    }
    plain(years);
    plain(RuntimeText(detailItem_.runtimeSeconds()));

    if (!detailItem_.officialRating.empty() && count < 8) {
        facts[count].icon = nullptr;
        facts[count].tint = Palette::TextDim;
        facts[count].text = detailItem_.officialRating;
        facts[count].chip = true;
        ++count;
    }
    if (detailItem_.communityRating > 0.0 && count < 8) {
        facts[count].icon = Icon::Star;
        facts[count].tint = Palette::Rating;
        facts[count].text = bj::ToString(detailItem_.communityRating, 1);
        facts[count].chip = false;
        ++count;
    }
    if (detailItem_.criticRating > 0.0 && count < 8) {
        facts[count].icon = nullptr;   // the tomato is a picture, drawn below
        facts[count].tint = Palette::Danger;
        facts[count].text = bj::ToString((int)(detailItem_.criticRating + 0.5));
        facts[count].chip = false;
        ++count;
    }
    // A show's runtime is one episode's, which says nothing about when the
    // show ends.
    if (detailItem_.source != MediaSource::Seerr && !detailItem_.played &&
        detailItem_.type != "Series") {
        plain(EndsAtText(detailItem_.runtimeSeconds()));
    }
    if (count == 0) return 0;

    const int line   = render_.lineHeight(FontSize::Body);
    const int height = line + 8;
    const int gap    = 18;
    int cursor = x;
    int top    = y;
    int used   = height;

    for (int i = 0; i < count; ++i) {
        const int textW = render_.textWidth(facts[i].text, FontSize::Small);
        const int iconW = facts[i].icon ? (line + 4) : 0;
        const int boxW  = textW + iconW + (facts[i].chip ? 18 : 0);

        if (cursor > x && cursor + boxW > x + width) {
            cursor = x;
            top   += height + 4;
            used  += height + 4;
        }

        if (facts[i].icon) {
            const SDL_Rect box = { cursor, top, line + 4, height };
            render_.drawUiIcon(facts[i].icon, box, facts[i].tint);
        }
        if (facts[i].chip) {
            const SDL_Rect chip = { cursor, top, boxW, height };
            render_.strokeRect(chip, Palette::PanelHi, 2);
            render_.drawText(facts[i].text, cursor + 9, top + 4,
                             FontSize::Small, Palette::TextDim);
        } else {
            render_.drawText(facts[i].text, cursor + iconW, top + 4,
                             FontSize::Small, facts[i].tint);
        }
        cursor += boxW + gap;
    }
    return used;
}


#if BJ_HAS_SERVICES
// One rule: a button that promises watching needs the offer to be included
// with a subscription AND the service to be one this profile pays for.
// Anything failing either half is a different tier.
int App::drawWhereToWatch(int x, int y, int width)
{
    const Profile& profile = Profiles::Current();

    // Owning it answers the question.
    if (detailItem_.source != MediaSource::Seerr) return 0;

    // Nothing set up that could say where it is, so the block says what
    // it needs rather than leaving a hole.
    const bool canAsk = !profile.tmdbKey.empty() || seerr_.configured();
    if (!canAsk || profile.region.empty()) {
        const int top = y;
        const char* line =
            canAsk ? "Where this is streaming depends on where you are. Pick "
                     "a region in your profile."
                   : "A free TMDB key adds where this is streaming, and what "
                     "it costs. It lives in your profile and takes a minute.";
        y += render_.drawTextWrapped(line, x, y, width, FontSize::Small,
                                     Palette::TextDim, 3);
        y += 10;

        // No pointer, no button: name the way there instead of drawing
        // something the stick cannot reach.
        if (!hasPointer()) {
            y += render_.drawTextWrapped("Settings, then Profile.", x, y,
                                         width, FontSize::Small,
                                         Palette::TextDim, 1);
            return y - top;
        }

        const int chipW = 190;
        const SDL_Rect chip = { x, y, chipW, 46 };
        noteZone(chip, HitZone::Kind::Account, 0);
        render_.fillRoundedRect(chip, 10, isPressed(chip) ? Palette::PanelHi
                                                          : Palette::Panel);
        render_.strokeRect(chip, Palette::PanelHi, 2);
        render_.drawText("Open your profile", chip.x + chip.w / 2,
                         chip.y + 12, FontSize::Small, Palette::TextDim,
                         Align::Center);
        return (y + 46) - top;
    }

    if (!detailWatch_.asked) return 0;
    std::vector<const WatchOffer*> now, paid, theirs;
    for (size_t i = 0; i < detailWatch_.offers.size(); ++i) {
        const WatchOffer& offer = detailWatch_.offers[i];
        const bool included = (offer.tier == WatchTier::Flatrate);
        const bool have     = profile.subscribesTo(offer.provider.id);

        // Watchable now at no further cost. Whether that is a subscription
        // or free to all matters to an accountant, not to a viewer.
        if ((included && have) || offer.tier == WatchTier::Free ||
            offer.tier == WatchTier::Ads) {
            now.push_back(&offer);
            continue;
        }
        if (offer.tier == WatchTier::Rent || offer.tier == WatchTier::Buy) {
            // Rent and buy are usually the same storefronts.
            bool already = false;
            for (size_t k = 0; k < paid.size(); ++k) {
                if (paid[k]->provider.id == offer.provider.id) {
                    already = true;
                    break;
                }
            }
            if (!already) paid.push_back(&offer);
            continue;
        }
        // Included with a subscription somebody else has.
        theirs.push_back(&offer);
    }
    if (now.empty() && paid.empty() && theirs.empty()) return 0;

    const int top = y;

    struct Group { const char* heading; std::vector<const WatchOffer*>* offers; };
    const Group groups[] = {
        { "Watch now", &now  },
        { "Buy from",  &paid },
    };

    for (int g = 0; g < 2; ++g) {
        if (groups[g].offers->empty()) continue;
        render_.drawText(groups[g].heading, x, y, FontSize::Small,
                         Palette::Accent);
        y += 28;

        int cx = x;
        for (size_t i = 0; i < groups[g].offers->size(); ++i) {
            const WatchOffer& offer = *(*groups[g].offers)[i];
            const int labelWidth =
                render_.textWidth(offer.provider.name, FontSize::Small);
            const int chipW = labelWidth + 74;
            if (cx + chipW > x + width) { cx = x; y += 62; }

            const SDL_Rect chip = { cx, y, chipW, 52 };
            if (hasPointer()) {
                // Which offer, not which group and position: the grouping
                // is worked out here and where the press is handled, and
                // two copies drift.
                const int at = (int)(&offer - &detailWatch_.offers[0]);
                noteZone(chip, HitZone::Kind::WatchOn, at);
            }
            render_.fillRoundedRect(chip, 10, (g == 0) ? Palette::Panel
                                                       : Palette::Background);
            render_.strokeRect(chip, (g == 0) ? Palette::Accent
                                              : Palette::PanelHi, 2);

            SDL_Texture* logo = nullptr;
            if (!offer.provider.logoPath.empty()) {
                logo = art_->get("service" + bj::ToString(offer.provider.id),
                                 "logo", 40, 40,
                                 "https://image.tmdb.org/t/p/w154" +
                                     offer.provider.logoPath);
            }
            if (logo) drawIconFitted(logo, { chip.x + 8, chip.y + 6, 40, 40 });
            render_.drawTextClipped(offer.provider.name, chip.x + 52,
                                    chip.y + 16, labelWidth + 8,
                                    FontSize::Small, Palette::Text);
            cx += chipW + 10;
        }
        y += 68;
    }

    // One quiet line, not buttons nobody here can press. It is on the page
    // to explain why the thing under it is a request.
    if (!theirs.empty()) {
        std::string names;
        for (size_t i = 0; i < theirs.size() && i < 4; ++i) {
            if (!names.empty()) names += (i + 1 == theirs.size()) ? " and "
                                                                  : ", ";
            names += theirs[i]->provider.name;
        }
        if (theirs.size() > 4) names += " and others";
        y += render_.drawTextWrapped("Also on " + names +
                                     ", which your profile does not list.",
                                     x, y, width, FontSize::Small,
                                     Palette::TextDim, 2);
        y += 10;
    }

    // Their terms ask for the credit and the mark. It doubles as the way to
    // the title's page on their site.
    render_.drawText("Streaming data from JustWatch, through", x, y,
                     FontSize::Small, Palette::TextDim);
    y += 26;
    if (iconTmdb_) {
        // The long variant: the short one has a bar that reads as a stray
        // blob at this size.
        const SDL_Rect mark = { x, y, 200, 22 };
        if (hasPointer() && !detailItem_.tmdbId.empty()) {
            noteZone({ mark.x - 6, mark.y - 8, mark.w + 12, mark.h + 16 },
                     HitZone::Kind::LookUp, 0);
        }
        drawIconFitted(iconTmdb_, mark, isPressed(mark) ? 160 : 255);
        y += 30;
    } else {
        render_.drawText("TMDB", x, y, FontSize::Small, Palette::TextDim);
        y += 26;
    }
    return y - top;
}
#endif

int App::detailDeeds(DetailDeed* out) const
{
    int count = 0;
    if (detailItem_.source == MediaSource::Seerr) {
        // Not a play button: this asks somebody to fetch it, and it comes
        // after the ways to watch it now.
        if (detailItem_.requestStatus == 0 && seerr_.configured()) {
            out[count++] = { Icon::Add, "Request", Action::Accept,
                             HitZone::Kind::Action, false, false, iconSeerr_ };
        }
        return count;
    }

    // A show is a way into its seasons, not something to play.
    if (detailItem_.type == "Series") {
        out[count++] = { Icon::Next, "Episodes", Action::Accept,
                         HitZone::Kind::Action, true, false, nullptr };
    } else {
        out[count++] = { Icon::Play,
                         detailItem_.partiallyWatched() ? "Resume" : "Play",
                         Action::Accept, HitZone::Kind::Action, true, false,
                         nullptr };
    }
    if (detailItem_.partiallyWatched() && detailItem_.type != "Series") {
        out[count++] = { Icon::Repeat, "Start over", Action::Refresh,
                         HitZone::Kind::Action, false, false, nullptr };
    }
#if BJ_HAS_BROWSER
    if (!detailItem_.trailerUrl.empty()) {
        out[count++] = { Icon::Trailer, "Trailer", Action::None,
                         HitZone::Kind::Trailer, false, false, nullptr };
    }
#endif
    out[count++] = { Icon::Heart,
                     detailItem_.isFavorite ? "Remove from favorites"
                                            : "Add to favorites",
                     Action::Options,
                     HitZone::Kind::Action, false, detailItem_.isFavorite,
                     nullptr };
    out[count++] = { Icon::Check,
                     detailItem_.played ? "Mark unwatched" : "Mark watched",
                     Action::Menu,
                     HitZone::Kind::Action, false, detailItem_.played,
                     nullptr };
    return count;
}

int App::drawDetailActions(int x, int y, int width)
{
    DetailDeed deeds[kMaxDetailDeeds];
    const int count = detailDeeds(deeds);
    if (count == 0) return 0;

    const int side = SchemeIsTouch(inputScheme_) ? 72 : 56;
    const int gap  = 14;
    // A finger or a mouse: touch alone leaves a desktop page unclickable.
    const bool pointer = hasPointer();
    int cursor = x;
    int top    = y;
    int used   = side;
    int focusedAt = -1;

    for (int i = 0; i < count; ++i) {
        if (cursor > x && cursor + side > x + width) {
            cursor = x;
            top   += side + gap;
            used  += side + gap;
        }
        const SDL_Rect box = { cursor, top, side, side };
        // By index rather than by action: Accept from a pad means whatever
        // the pad is on, and a click means the circle under the pointer.
        if (pointer) noteZone(box, HitZone::Kind::DetailDeed, i);

        const bool down = isPressed(box);
        // Shown whenever the last thing touched was not a pointer. A Mac
        // always has a mouse, and keying through this row with no mark on
        // it meant guessing.
        const bool focused = !SchemeIsTouch(inputScheme_) &&
                             detailSimilarFocus_ < 0 && i == detailActionFocus_;
        if (focused) focusedAt = i;

        if (deeds[i].image) {
            // Its own colors and shape: a recolored or squared mark stops
            // being the one people recognize.
            if (!down) render_.fillRoundedRect(box, side / 2, Palette::Panel);
            if (focused) render_.strokeRect(box, Palette::Accent, 3);
            const SDL_Rect big = { box.x + side / 6, box.y + side / 6,
                                   side - (side / 6) * 2,
                                   side - (side / 6) * 2 };
            drawIconFitted(deeds[i].image, big, down ? 160 : 255);
        } else {
            // A disc behind every glyph, so the row reads as buttons, and
            // a filled one for where the pad is.
            render_.fillRoundedRect(box, side / 2,
                                    focused ? Palette::Accent
                                  : down    ? Palette::PanelHi
                                            : Palette::Panel);
            const int glyph = side / 2;
            const SDL_Rect at = { box.x + (side - glyph) / 2,
                                  box.y + (side - glyph) / 2, glyph, glyph };
            if (deeds[i].icon && render_.hasUiIconFont()) {
                const Color ink = focused        ? Palette::Text
                                : deeds[i].lit   ? Palette::Accent
                                : deeds[i].primary ? Palette::Text
                                                 : Palette::TextDim;
                render_.drawUiIcon(deeds[i].icon, at, ink);
            } else {
                drawTransportButton(box, deeds[i].icon, deeds[i].label,
                                    deeds[i].primary, deeds[i].lit, glyph);
            }
        }
        cursor += side + gap;
    }

    // What the focused one does, under the row: a glyph alone is a guess
    // from across a room. Space is kept for it whether or not anything is
    // focused, so the page does not jump as focus comes and goes.
    if (!SchemeIsTouch(inputScheme_)) {
        const int labelTop = y + used + 8;
        if (focusedAt >= 0) {
            render_.drawText(deeds[focusedAt].label, x, labelTop,
                             FontSize::Small, Palette::Text);
        }
        used += 8 + render_.lineHeight(FontSize::Small);
    }
    return used;
}

// Faces, because a list of names is a list and a row of faces is a cast.
int App::drawCastShelf(int top)
{
    std::vector<const JfPerson*> people;
    for (const JfPerson& person : detailItem_.people) {
        if (person.primaryTag.empty() || person.id.empty()) continue;
        people.push_back(&person);
        if (people.size() >= 20) break;
    }
    if (people.empty()) return top;

    const int margin = 40;
    const int left   = margin;
    const int width  = logicalW_ - margin * 2;
    const int faceW  = 150;
    const int faceH  = (faceW * 3) / 2;
    const int gap    = 16;
    const int stride = faceW + gap;
    const int rowH   = faceH + 62;

    render_.drawText("Cast and crew", left, top, FontSize::Body,
                     Palette::TextDim);
    const int tileTop = top + 32;

    const SDL_Rect band = { left, tileTop, width, rowH - 32 };
    const float span = (float)((int)people.size() * stride - gap);
    Shelf& shelf = shelfFor(kShelfCast, band, span - (float)width);
    const int slide = (int)(shelf.offset + 0.5f);

    render_.pushClip(band);
    for (size_t i = 0; i < people.size(); ++i) {
        const SDL_Rect face = { left + (int)i * stride - slide, tileTop,
                                faceW, faceH };
        if (face.x + faceW < band.x) continue;
        if (face.x > band.x + band.w) break;

        render_.fillRoundedRect(face, 8, Palette::Panel);
        // A face from outside the library brings its own address.
        const std::string url =
            people[i]->imageUrl.empty()
                ? client_.imageUrl(people[i]->id, people[i]->primaryTag,
                                   faceW, faceH)
                : people[i]->imageUrl;
        if (SDL_Texture* tex = art_->get(people[i]->id, people[i]->primaryTag,
                                         faceW, faceH, url)) {
            render_.drawTextureCover(tex, face);
        }
        render_.drawTextClipped(people[i]->name, face.x, face.y + faceH + 8,
                                faceW, FontSize::Small, Palette::Text);
        const std::string under = people[i]->role.empty() ? people[i]->type
                                                          : people[i]->role;
        if (!under.empty()) {
            render_.drawTextClipped(under, face.x, face.y + faceH + 30, faceW,
                                    FontSize::Small, Palette::TextDim);
        }
    }
    render_.popClip();
    return top + rowH + 16;
}

int App::drawSimilarShelf(int top)
{
    if (detailSimilar_.empty()) return top;

    const int margin = 40;
    const int left   = margin;
    const int width  = logicalW_ - margin * 2;
    const int tileW  = 170;
    const int tileH  = (tileW * 3) / 2;
    const int gap    = 16;
    const int stride = tileW + gap;
    const int rowH   = tileH + 60;

    render_.drawText("More like this", left, top, FontSize::Body,
                     Palette::TextDim);
    const int tileTop = top + 32;

    const SDL_Rect band = { left, tileTop, width, rowH - 32 };
    const float span = (float)((int)detailSimilar_.size() * stride - gap);
    Shelf& shelf = shelfFor(kShelfSimilar, band, span - (float)width);
    if (detailSimilarFocus_ >= 0) {
        const float want = (float)(detailSimilarFocus_ * stride);
        if (want < shelf.offset) shelf.offset = want;
        const float right = want + (float)tileW;
        if (right > shelf.offset + (float)width) {
            shelf.offset = right - (float)width;
        }
        if (shelf.offset < 0.0f) shelf.offset = 0.0f;
    }
    const int slide = (int)(shelf.offset + 0.5f);

    render_.pushClip(band);
    for (size_t i = 0; i < detailSimilar_.size(); ++i) {
        const SDL_Rect tile = { left + (int)i * stride - slide, tileTop,
                                tileW, tileH };
        if (tile.x + tileW < band.x) continue;
        if (tile.x > band.x + band.w) break;

        drawTile(detailSimilar_[i], tile, (int)i == detailSimilarFocus_);
        noteZone({ tile.x, tile.y, tile.w, tile.h + 26 },
                 HitZone::Kind::SimilarTile, (int)i);
        render_.drawTextClipped(detailSimilar_[i].name, tile.x,
                                tile.y + tileH + 8, tileW, FontSize::Small,
                                Palette::TextDim);
    }
    render_.popClip();
    return top + rowH + 16;
}

void App::clampDetailScroll()
{
    const int body = logicalH_ - kTopBarHeight - kHintBarHeight;
    const float most = (float)(detailHeight_ > body ? detailHeight_ - body : 0);
    if (detailScrollPx_ > most) detailScrollPx_ = most;
    if (detailScrollPx_ < 0.0f) detailScrollPx_ = 0.0f;
}

namespace {

const char* kPlayerMenuTitles[] = { "Audio", "Subtitles", "Version", "Chapters" };

constexpr int kPlayerMenuWidth = 420;

}  // namespace

std::vector<int> App::playerMenuTabs() const
{
    std::vector<int> tabs;
    const JfMediaSource* source = playPlan_.source();
    if (source && source->ofType("Audio").size() > 1) tabs.push_back(0);
    if (source && !source->ofType("Subtitle").empty()) tabs.push_back(1);
    if (playPlan_.sources.size() > 1) tabs.push_back(2);
    if (!playingItem_.chapters.empty()) tabs.push_back(3);
    return tabs;
}

int App::playerMenuOptionCount(int tab) const
{
    const JfMediaSource* source = playPlan_.source();
    if (!source) return 0;
    switch (tab) {
        case 0: return (int)source->ofType("Audio").size();
        case 1: return (int)source->ofType("Subtitle").size() + 1;
        case 2: return (int)playPlan_.sources.size();
        case 3: return (int)playingItem_.chapters.size();
        default: return 0;
    }
}

void App::applyPlayerMenuChoice(int tab, int row)
{
    const JfMediaSource* source = playPlan_.source();
    if (!source) return;

    if (tab == 0) {
        std::vector<const JfStream*> audio = source->ofType("Audio");
        if (row < 0 || row >= (int)audio.size()) return;
        if (audio[(size_t)row]->index == playAudioIndex_) return;
        playAudioIndex_ = audio[(size_t)row]->index;
        rememberTracks();
        restartPlaybackWithTracks();
        return;
    }

    if (tab == 1) {
        if (row == 0) {
            playSubtitleIndex_ = -1;
            subtitleCues_.clear();
            subtitleCueHint_ = 0;
            ++subtitleRequestId_;
            rememberTracks();
            toast("Subtitles off");
            return;
        }
        std::vector<const JfStream*> subs = source->ofType("Subtitle");
        const int which = row - 1;
        if (which < 0 || which >= (int)subs.size()) return;
        const JfStream* stream = subs[(size_t)which];
        if (stream->index == playSubtitleIndex_) return;
        playSubtitleIndex_ = stream->index;
        rememberTracks();
        if (stream->isText) {
            // Fetched and drawn here, so the stream itself is untouched.
            loadSubtitleTrack(stream->index);
        } else {
            // A bitmap track only exists inside the picture, so the server
            // has to draw it and the stream restarts.
            subtitleCues_.clear();
            restartPlaybackWithTracks();
        }
        return;
    }

    if (tab == 3) {
        if (row < 0 || row >= (int)playingItem_.chapters.size()) return;
        seekTargetSeconds_ = (double)playingItem_.chapters[(size_t)row].seconds();
        seekApplyAtMs_ = Platform::NowMs();
        return;
    }

    if (tab == 2) {
        if (row < 0 || row >= (int)playPlan_.sources.size()) return;
        if (row == playSourceIndex_) return;
        playSourceIndex_ = row;
        // A different file has different track numbering.
        playAudioIndex_    = -1;
        playSubtitleIndex_ = -1;
        subtitleCues_.clear();
        restartPlaybackWithTracks();
    }
}

void App::restartPlaybackWithTracks()
{
    if (!player_) return;
    JfItem target = playingItem_;
    const double position =
        player_->startOffsetSeconds() + player_->positionSeconds();
    target.resumeTicks = (int64_t)(position * 10000000.0);
    playerMenuOpen_ = false;
    startPlayback(target, false);
}

void App::loadSubtitleTrack(int streamIndex)
{
    subtitleCues_.clear();
    subtitleCueHint_ = 0;
    if (streamIndex < 0) return;

    const int requestId = ++subtitleRequestId_;
    const std::string itemId = playingItem_.id;
    const std::string sourceId = playPlan_.mediaSourceId;
    subtitlesLoading_ = true;
    pool_.submit([this, requestId, itemId, sourceId, streamIndex] {
        std::string error;
        std::vector<JellyfinClient::JfCue> cues =
            client_.subtitles(itemId, sourceId, streamIndex, error);
        subtitlesLoading_ = false;
        pool_.post([this, requestId, cues, error] {
            if (requestId != subtitleRequestId_) return;
            if (cues.empty()) {
                toast(error.empty() ? "No subtitles in that track" : error);
                return;
            }
            subtitleCues_    = cues;
            subtitleCueHint_ = 0;
        });
    });
}

void App::drawSubtitles(const SDL_Rect& video, int bandTop)
{
    if (subtitleCues_.empty() || !player_) return;

    const double now = player_->startOffsetSeconds() + player_->positionSeconds();

    // Playback runs forward, so the search starts where the last one landed
    // and only walks back when the viewer has seeked.
    if (subtitleCueHint_ >= (int)subtitleCues_.size() ||
        subtitleCues_[(size_t)subtitleCueHint_].start > now) {
        subtitleCueHint_ = 0;
    }
    int found = -1;
    for (int i = subtitleCueHint_; i < (int)subtitleCues_.size(); ++i) {
        const JellyfinClient::JfCue& cue = subtitleCues_[(size_t)i];
        if (cue.start > now) break;
        subtitleCueHint_ = i;
        if (cue.end >= now) { found = i; break; }
    }
    if (found < 0) return;

    // Bottom up, so a two line cue grows from a one line cue's baseline.
    std::vector<std::string> lines;
    const std::string& text = subtitleCues_[(size_t)found].text;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        lines.push_back(text.substr(pos, eol - pos));
        pos = eol + 1;
    }

    const int lineHeight = 34;
    int baseline = bandTop > 0
                 ? bandTop + 12
                 : video.y + video.h - 24 - (int)lines.size() * lineHeight;
    if (baseline < 0) baseline = 0;

    const int cx = video.w > 0 ? video.x + video.w / 2 : logicalW_ / 2;
    for (size_t i = 0; i < lines.size(); ++i) {
        const int y = baseline + (int)i * lineHeight;
        render_.drawText(lines[i], cx + 2, y + 2, FontSize::Title,
                         Palette::Outline, Align::Center);
        render_.drawText(lines[i], cx, y, FontSize::Title,
                         Palette::Text, Align::Center);
    }
}

void App::handlePlayerMenuAction(Action action)
{
    std::vector<int> tabs = playerMenuTabs();
    if (tabs.empty()) { playerMenuOpen_ = false; return; }
    if (playerMenuTab_ >= (int)tabs.size()) playerMenuTab_ = 0;

    const int tab = tabs[(size_t)playerMenuTab_];
    const int count = playerMenuOptionCount(tab);

    switch (action) {
        case Action::Back:
        case Action::Options:
            playerMenuOpen_ = false;
            break;
        case Action::Left:
            if (playerMenuTab_ > 0) { --playerMenuTab_; playerMenuRow_ = 0; }
            break;
        case Action::Right:
            if (playerMenuTab_ + 1 < (int)tabs.size()) { ++playerMenuTab_; playerMenuRow_ = 0; }
            break;
        case Action::Up:
            if (playerMenuRow_ > 0) --playerMenuRow_;
            break;
        case Action::Down:
            if (playerMenuRow_ + 1 < count) ++playerMenuRow_;
            break;
        case Action::Accept:
            applyPlayerMenuChoice(tab, playerMenuRow_);
            playerMenuOpen_ = false;
            break;
        default:
            break;
    }
}

void App::drawPlayerMenu()
{
    std::vector<int> tabs = playerMenuTabs();
    if (tabs.empty()) return;
    if (playerMenuTab_ >= (int)tabs.size()) playerMenuTab_ = 0;

    const int tab = tabs[(size_t)playerMenuTab_];
    const JfMediaSource* source = playPlan_.source();
    if (!source) return;

    const int panelW = kPlayerMenuWidth;
    const int panelX = logicalW_ - panelW - 40;
    const int panelY = 60;
    const int panelH = logicalH_ - 160;
    render_.fillRoundedRect({ panelX, panelY, panelW, panelH }, 12, Palette::Panel);

    int x = panelX + 20;
    for (size_t i = 0; i < tabs.size(); ++i) {
        const bool active = (int)i == playerMenuTab_;
        const std::string title = kPlayerMenuTitles[tabs[i]];
        const int width = render_.textWidth(title, FontSize::Body) + 24;
        if (active) {
            render_.fillRoundedRect({ x - 10, panelY + 14, width, 34 }, 8,
                                    Palette::Accent);
        }
        render_.drawText(title, x + 2, panelY + 20, FontSize::Body,
                         active ? Palette::Text : Palette::TextDim);
        x += width + 8;
    }

    const int rowHeight = 40;
    const int listTop = panelY + 66;
    const int visible = (panelH - 76) / rowHeight;
    int first = 0;
    if (playerMenuRow_ >= visible) first = playerMenuRow_ - visible + 1;

    const int count = playerMenuOptionCount(tab);
    for (int i = first; i < count && i - first < visible; ++i) {
        const int y = listTop + (i - first) * rowHeight;
        const bool focused = (i == playerMenuRow_);
        noteZone({ panelX + 10, y - 4, panelW - 20, rowHeight - 4 },
                 HitZone::Kind::MenuRow, i);
        if (focused) {
            render_.fillRoundedRect({ panelX + 10, y - 4, panelW - 20, rowHeight - 4 },
                                    8, Palette::PanelHi);
        }

        std::string label;
        bool current = false;
        if (tab == 0) {
            std::vector<const JfStream*> audio = source->ofType("Audio");
            label   = audio[(size_t)i]->label();
            current = audio[(size_t)i]->index == playAudioIndex_;
        } else if (tab == 1) {
            if (i == 0) {
                label   = "Off";
                current = playSubtitleIndex_ < 0;
            } else {
                std::vector<const JfStream*> subs = source->ofType("Subtitle");
                label   = subs[(size_t)(i - 1)]->label();
                current = subs[(size_t)(i - 1)]->index == playSubtitleIndex_;
            }
        } else if (tab == 2) {
            const JfMediaSource& src = playPlan_.sources[(size_t)i];
            label = src.name.empty() ? src.container : src.name;
            if (label.empty()) label = "Version " + bj::ToString(i + 1);
            current = (i == playSourceIndex_);
        } else {
            const JfChapter& chapter = playingItem_.chapters[(size_t)i];
            const int seconds = chapter.seconds();
            char clock[16];
            std::snprintf(clock, sizeof(clock), "%d:%02d:%02d",
                          seconds / 3600, (seconds / 60) % 60, seconds % 60);
            label = std::string(clock) + "   " +
                    (chapter.name.empty() ? "Chapter " + bj::ToString(i + 1)
                                          : chapter.name);
        }

        render_.drawTextClipped(label, panelX + 24, y, panelW - 70,
                                FontSize::Body,
                                focused ? Palette::Text : Palette::TextDim);
        // A dot rather than a glyph: the console fonts are ASCII only.
        if (current) {
            render_.fillRoundedRect({ panelX + panelW - 34, y + 9, 10, 10 }, 5,
                                    Palette::Accent);
        }
    }
}

void App::drawPlayer()
{
    if (upNextShown_) { drawUpNext(); return; }
    render_.clear({ 0, 0, 0 });

    const Player::State state = player_ ? player_->state() : Player::State::Idle;
    const int cx = logicalW_ / 2;

    if (state == Player::State::Failed) {
        render_.drawText("Cannot play this", cx, logicalH_ / 2 - 30,
                         FontSize::Title, Palette::Text, Align::Center);
        render_.drawText(player_ ? player_->errorText() : "", cx, logicalH_ / 2 + 20,
                         FontSize::Body, Palette::Danger, Align::Center);
        return;
    }

    const bool showControls = player_ && (player_->paused() ||
                                          seekTargetSeconds_ >= 0.0 ||
                                          Platform::NowMs() < controlsUntilMs_);

    // The picture shrinks above the controls rather than being drawn over:
    // the Wii U draws video with the GPU directly, leaving shaders and
    // textures bound that SDL believes are still its own.
    const int controlsHeight =
        showControls ? (SchemeIsTouch(inputScheme_) ? 180 : 140) : 0;

    // The Wii U draws the picture last and with the GPU directly, so nothing
    // can be laid over it. Subtitles get a band of their own there instead.
#if defined(__WIIU__)
    const int subtitleBand = subtitleCues_.empty() ? 0 : 80;
#else
    const int subtitleBand = 0;
#endif
    const int videoBottom = logicalH_ - controlsHeight - subtitleBand;

    if (showControls && player_) {
        const int top = videoBottom;
        render_.fillRect({ 0, top, logicalW_, controlsHeight }, Palette::Panel);

        render_.drawTextClipped(playingItem_.name, 40, top + 14,
                                logicalW_ - 320, FontSize::Title, Palette::Text);

        // Where the seek will land, not where playback still is.
        const double position = (seekTargetSeconds_ >= 0.0)
            ? seekTargetSeconds_
            : player_->startOffsetSeconds() + player_->positionSeconds();
        const double duration = playingItem_.runtimeSeconds() > 0
            ? (double)playingItem_.runtimeSeconds()
            : player_->durationSeconds();

        auto timeText = [](double seconds) {
            if (seconds < 0) seconds = 0;
            const int total = (int)seconds;
            char buf[32];
            if (total >= 3600) {
                std::snprintf(buf, sizeof(buf), "%d:%02d:%02d",
                              total / 3600, (total / 60) % 60, total % 60);
            } else {
                std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
            }
            return std::string(buf);
        };

        const std::string clock = timeText(position) +
                                  (duration > 0 ? "  /  " + timeText(duration) : "");
        render_.drawText(clock, logicalW_ - 40, top + 22, FontSize::Body,
                         Palette::TextDim, Align::Right);

        const SDL_Rect track = { 40, top + 66, logicalW_ - 80, 6 };
        // A 6 pixel bar is not a target, so the zone is the band around it.
        noteZone({ track.x, track.y - 26, track.w, 58 }, HitZone::Kind::Seek, 0);
        render_.fillRoundedRect(track, 3, Palette::PanelHi);
        if (duration > 0.0) {
            const double fraction = std::min(1.0, std::max(0.0, position / duration));
            SDL_Rect filled = track;
            filled.w = (int)(track.w * fraction + 0.5);
            if (filled.w > 0) {
                render_.fillRoundedRect(filled, 3,
                    seekTargetSeconds_ >= 0.0 ? Palette::AccentWarm : Palette::Accent);
            }
        }

        const char* status = (seekTargetSeconds_ >= 0.0) ? "Seeking"
                           : player_->paused()           ? "Paused" : "";

        if (SchemeIsTouch(inputScheme_)) {
            // The same bare glyphs music uses, so one transport row is one
            // thing to learn.
            struct Deed { const char* icon; const char* label; Action action;
                          bool primary; };
            const Deed deeds[] = {
                { player_->paused() ? Icon::Play : Icon::Pause,
                  player_->paused() ? "Play" : "Pause", Action::Accept,  true  },
                { Icon::Versions, "Tracks",             Action::Options, false },
                { Icon::Stop,     "Stop",               Action::Back,    false },
            };
            const int side = 64;
            const int gap  = 18;
            int at = 40;
            for (const Deed& deed : deeds) {
                const SDL_Rect box = { at, top + 84, side, side };
                if (hasPointer()) noteZone(box, deed.action);
                drawTransportButton(box, deed.icon, deed.label, deed.primary,
                                    false, side - 20);
                at += side + gap;
            }
        } else if (status[0]) {
            render_.drawText(status, 40, top + 84, FontSize::Small, Palette::Accent);
        }

        if (showDebug_ && settings_.diagnostics) {
            char stats[128];
            std::snprintf(stats, sizeof(stats), "queue %d  segments %d  dropped %d",
                          player_->queuedFrames(), player_->bufferedSegments(),
                          player_->droppedFrames());
            render_.drawText(stats, logicalW_ - 40, top + 84, FontSize::Small,
                             Palette::AccentWarm, Align::Right);
        }
    }

    if (state == Player::State::Opening || state == Player::State::Buffering) {
        const int phase = (int)((Platform::NowMs() / 350) % 4);
        render_.drawText(state == Player::State::Opening ? "Asking the server"
                                                         : "Buffering",
                         cx, videoBottom / 2 - 20, FontSize::Title,
                         Palette::Text, Align::Center);
        render_.drawText(std::string(phase, '.'), cx, videoBottom / 2 + 30,
                         FontSize::Huge, Palette::Accent, Align::Center);
        return;
    }

    // Letterboxed: sources are rarely exactly 16:9.
    const int frameW = haveVideoFrame_ ? currentVideoFrame_.width  : videoWidth_;
    const int frameH = haveVideoFrame_ ? currentVideoFrame_.height : videoHeight_;

    // The Wii U paints the picture last and with the GPU, so anything drawn
    // over that rectangle is lost. The track menu gets a strip of its own
    // there instead of sitting on top.
#if defined(__WIIU__)
    const int menuInset = playerMenuOpen_ ? kPlayerMenuWidth + 60 : 0;
#else
    const int menuInset = 0;
#endif
    const int videoWidth = logicalW_ - menuInset;

    SDL_Rect target{ 0, 0, 0, 0 };
    if (frameW > 0 && frameH > 0) {
        // A frame's own dimensions say nothing about non-square pixels.
        const double reported = player_ ? player_->displayAspect() : 0.0;
        const double videoAspect = reported > 0.0
            ? reported : (double)frameW / (double)frameH;
        const double areaAspect  = (double)videoWidth / (double)videoBottom;
        if (videoAspect > areaAspect) {
            target.w = videoWidth;
            target.h = (int)(videoWidth / videoAspect + 0.5);
        } else {
            target.h = videoBottom;
            target.w = (int)(videoBottom * videoAspect + 0.5);
        }
        target.x = (videoWidth - target.w) / 2;
        target.y = (videoBottom - target.h) / 2;
    }

#ifdef __WIIU__
    if (gx2Ready_ && haveVideoFrame_ && target.w > 0) {
        drawSubtitles(target, videoBottom);
        drawSeekFlash();
        if (playerMenuOpen_) drawPlayerMenu();
        // So the interface is on the frame before the GPU draws over it.
        SDL_RenderFlush(sdl_);

        const float left   = (float)target.x / logicalW_ * 2.0f - 1.0f;
        const float right  = (float)(target.x + target.w) / logicalW_ * 2.0f - 1.0f;
        const float top    = 1.0f - (float)target.y / logicalH_ * 2.0f;
        const float bottom = 1.0f - (float)(target.y + target.h) / logicalH_ * 2.0f;
        gx2Video_.draw(currentVideoFrame_, left, top, right, bottom);
    } else
#endif
    if (videoTexture_ && videoWidth_ > 0 && videoHeight_ > 0) {
        SDL_RenderCopy(sdl_, videoTexture_, nullptr, &target);
    }

#if !defined(__WIIU__)
    drawSubtitles(target, 0);
    drawSeekFlash();
    if (playerMenuOpen_) drawPlayerMenu();
#endif
}

void App::drawToast()
{
    if (toastText_.empty() || Platform::NowMs() > toastUntilMs_) return;

    const int w = render_.textWidth(toastText_, FontSize::Body) + 56;
    const int h = 56;
    const SDL_Rect box = { (logicalW_ - w) / 2, logicalH_ - kHintBarHeight - h - 24,
                           w, h };
    render_.fillRoundedRect(box, 10, Palette::PanelHi);
    render_.drawText(toastText_, logicalW_ / 2, box.y + 15,
                     FontSize::Body, Palette::Text, Align::Center);
}

void App::drawDebugOverlay()
{
    char line[256];
    std::snprintf(line, sizeof(line),
                  "art:%lu tex  %lu fetching   jobs:%lu   items:%lu   %dx%d",
                  (unsigned long)art_->textureCount(),
                  (unsigned long)art_->inFlightCount(),
                  (unsigned long)pool_.pendingJobs(),
                  (unsigned long)items_.size(), logicalW_, logicalH_);
    render_.fillRect({ 0, kTopBarHeight, logicalW_, 28 }, Palette::Shadow);
    render_.drawText(line, 12, kTopBarHeight + 4, FontSize::Small, Palette::AccentWarm);
}
