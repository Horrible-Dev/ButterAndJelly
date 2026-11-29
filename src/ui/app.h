// SPDX-License-Identifier: GPL-2.0-or-later

// app.h: screens, focus, and the navigation model.
//
// Network calls go to the worker pool and post their results back.

#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <SDL.h>

#ifdef __WIIU__
#include "platform/wiiu/gx2_video.h"
#endif

#include "core/jellyfin.h"
#include "core/profile.h"
#include "core/watch.h"
#include "core/seerr.h"
#include "core/features.h"
#include "core/settings.h"
#include "core/player.h"
#include "core/video_frame.h"
#include "core/worker.h"
#include "ui/art_cache.h"
#include "ui/input_hint.h"

#include "ui/render.h"

// A d-pad-shaped action, whatever produced it. Keyboard, GamePad, Pro
// Controller and Classic Controller all land here.
enum class Action {
    None, Up, Down, Left, Right,
    Accept, Back, Menu, Refresh,
    // The X button, whose meaning is the screen's.
    Options,
    PageUp, PageDown,
    Quit,
};

// How deep into a library the user has navigated. Movies stop at Library;
// shows go Library -> Seasons -> Episodes.
enum class LevelKind { Library, Seasons, Episodes, Folder,
                       // Music. Tracks draw as a list rather than a grid,
                       // because a song has no artwork of its own.
                       Albums, Artists, Genres, Playlists, Tracks };

// A browse level the user can come back to. Pushed on the way in so that
// going back restores the exact focus and scroll position they left.
struct BrowseLevel {
    LevelKind   kind = LevelKind::Library;
    std::string title;
    std::string parentId;
    std::string seriesId;
    std::vector<JfItem> items;
    int   itemIndex      = 0;
    float scrollPx       = 0.0f;
    float scrollTargetPx = 0.0f;
    // Where the listing had got to, so it carries on paging on the way back.
    std::function<void(int page, int requestId)> pageLoader;
    int   pageNext       = 0;
    int   pageTotal      = 0;
};

enum class Screen {
    Connecting,     // bringing up the network, restoring a session
    Servers,        // every server, found or kept, and how to sign into one
    Home,           // rows: carry on watching, next up, recently added
    Browse,         // sidebar of libraries + poster grid
    Profile,        // who is watching: region, services, key, servers
    Settings,       // playback, audio, video, request server, diagnostics
    About,          // credits and third party notices
    Detail,         // one item
    Playing,        // video on screen
};

// One per row, so two shelves on a page do not drag each other about.
struct Shelf {
    float    offset    = 0.0f;   // how far along, in layout units
    float    velocity  = 0.0f;   // units per frame, decaying after a flick
    float    maxOffset = 0.0f;   // set as it is drawn, so the pump can clamp
    SDL_Rect rect{};             // where it was, so a touch can find it
    uint64_t seen      = 0;      // the frame it last drew, to ignore stale ones
};

// One horizontal row on the home screen.
struct HomeRow {
    std::string title;
    std::vector<JfItem> items;
    int  focus = 0;      // which item is selected

    // Search groups only. What the row means decides the badge its tiles
    // carry and whether the focus is allowed to stop on it at all.
    enum class Kind { Plain, Library, OnService, Requestable, Unavailable };
    Kind kind = Kind::Plain;
};

// How a sideways row is laid out. Home and search draw the same row through
// the same code and differ only in these.
struct ShelfStyle {
    FontSize heading    = FontSize::Body;
    int      headingGap = 34;   // heading top to tile top
    int      trailing   = 56;   // the captions, and the gap under them
    bool     badges     = false;
    bool     dimmed     = false;
};

// Where something was drawn, so a tap can find it. Rebuilt every draw and
// tested against the previous frame, which is current: the layout only moves
// in response to input, and input is handled between frames.
struct HitZone {
    enum class Kind {
        Action,      // behaves as if `action` had been pressed
        Tile,        // grid tile, index into items_
        HomeTile,    // home screen, index is row * 1000 + column
        SearchTile,  // a search result, same row * 1000 + column
        ProfileRow,  // a row of the profile screen
        PickerRow,   // a row of the list a profile row opened
        Account,     // the name in the top bar, which is the way into a profile
        WatchOn,     // a service chip under a title, index unused
        LookUp,      // opens a title's TMDB page, for reading up on it
        Sidebar,     // index into sidebar_
        Service,     // the bottom bar, index is a MediaSource
        SettingRow,  // index into the settings list
        MenuRow,     // index into whichever menu is open
        ServerRow,   // index into the Servers screen's row list
        MusicTab,    // a section of a music library, index into the sections
        QueueRow,    // a track further down the queue, index into it
        Key,         // on screen keyboard, index is row * 100 + column
        Seek,        // the scrub bar, index unused
        Menu,        // opens the sidebar drawer, index unused
        Scrim,       // the dimmed content behind an open drawer, closes it
        MiniPlayer,  // the strip in the sidebar, back to the full player
        MiniToggle,  // that strip's play and pause
        SimilarTile, // a poster in More Like This, index into that list
        Trailer,     // opens the trailer link, index unused
        DetailDeed,  // a circle under the title, index into detailDeeds()
        EditServer,  // that server's gear, index into savedServers_
        SheetRow,    // a row of the panel over the Servers list,
                     // index is row * 100 + which swatch, 0 for the row itself
        TextField,   // the field being typed into, raises the keyboard again
        TextDone,    // keeps what was typed
        TextCancel,  // throws it away
    };
    SDL_Rect rect{};
    Kind     kind   = Kind::Action;
    Action   action = Action::None;
    int      index  = 0;
};

// An entry in the sidebar. Home and Search sit above the libraries.
struct SidebarEntry {
    // Services is the tab row at the bottom. Music is the sections a music
    // library is browsed through, which Jellyfin exposes as separate
    // endpoints rather than one listing with a filter.
    enum class Kind { Home, Search, Discover, Requests, Library, Music,
                      Settings, Services } kind = Kind::Library;
    std::string title;
    std::string libraryId;
    int         mode = 0;      // Discover: which list. Requests: which filter.
};

class App {
public:
    App();
    ~App();

    bool init(SDL_Window* window, SDL_Renderer* renderer);

    void setSettings(const Settings& settings);
    void shutdown();

    // Returns false once the user has asked to quit.
    bool frame();

private:
#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    void replayKeys();
#endif
    // ---- pointer ----
    // Touch arrives as mouse events. A press that moves far enough becomes
    // a scroll instead of a tap.
    void  clipZones(const SDL_Rect* clip);   // sets the renderer clip too
    void  pushZone(const HitZone& zone);
    void  noteZone(const SDL_Rect& rect, Action action);
    void  noteZone(const SDL_Rect& rect, HitZone::Kind kind, int index);
    const HitZone* zoneAt(int x, int y) const;
    bool  handlePointer(const SDL_Event& event);
    void  scrollBy(float pixels);
    void  scrollSidebarBy(float pixels);
    void  tapZone(const HitZone& zone);
    // Window coordinates into the coordinates everything is drawn in.
    void  toLogical(int windowX, int windowY, int* outX, int* outY) const;

    // ---- input ----
    Action translate(const SDL_Event& event) const;
    // Directions from a held d-pad or stick, repeated while held. Menus are
    // long enough that stepping once per press is not usable.
    void   pumpHeldDirection();
    void   openController(int deviceIndex);
    void   closeController(SDL_JoystickID which);
    void   handleAction(Action action);
    void   dispatchAction(Action action);
#if BJ_HANDHELD
    // A phone's sidebar is a drawer, so focus there with the drawer shut
    // is focus nobody can see. Squares the two up after every action.
    void   settleSidebarFocus(Action action, bool wasSidebar);
    // The page above everything on a phone. Rows already fetched are kept.
    void   backToHome();
#endif
    // Nothing above the current page, so back means leave.
    bool   atRootScreen() const;
    void   handleBrowseAction(Action action);
    void   drawBrowseMenu();
    void   handleBrowseMenuAction(Action action);
    int    browseMenuOptionCount(int tab) const;
    void   applyBrowseMenuChoice(int tab, int row);
    // What the grid query should carry, given the menu's current state.
    void   applyBrowseFilters(JfQuery& query) const;
    // Changes with the view, so two views cannot share a cached listing.
    std::string browseCacheKey(const std::string& libraryId) const;
    void   loadBrowseFilterOptions(const std::string& libraryId);
    // Fetches the next page as the selection nears the end.
    void   maybeLoadMore();
    // Drops any paging state, so a new listing does not append to the old.
    void   resetPaging();
    // Clears the grid and points it at a new listing, then takes the first
    // page when it lands. Shared by every screen that is a grid of items.
    int    resetGrid(LevelKind kind, const std::string& title);
    int    beginGridLoad(const std::string& title);
    void   firstPage(int requestId, const std::vector<JfItem>& items,
                     const std::string& error, int nextPage, int total);
    void   appendPage(int requestId, const std::vector<JfItem>& items,
                      int nextPage, int total);
    void   handleDetailAction(Action action);

    // ---- music ----
    // Playing a track queues everything beside it.
    bool   openMusicItem(const JfItem& item, const std::vector<JfItem>& list,
                         int index);
    bool   isMusicLibrary(const std::string& libraryId) const;
    // Which item types a library holds, for queries that need telling.
    std::string browseItemTypes(const std::string& libraryId) const;
    void   loadMusicSection(int section, const std::string& libraryId);
    void   loadAlbumTracks(const JfItem& album);
    void   loadArtistAlbums(const JfItem& artist);
    void   loadGenreAlbums(const JfItem& genre);
    void   loadPlaylistTracks(const JfItem& playlist);
    void   playQueue(const std::vector<JfItem>& tracks, int from);
    bool   advanceQueue(int step);
    // An icon replaces the label where one is given, so a control that has
    // a glyph is not also spelled out.
    void   drawButton(const SDL_Rect& box, const std::string& label,
                      bool primary, bool focused = false,
                      SDL_Texture* icon = nullptr);
    // The Now Playing transport, which is drawn as bare glyphs rather than
    // as the boxed buttons the rest of the app uses.
    void   drawTransportButton(const SDL_Rect& box, const char* icon,
                               const std::string& label, bool primary,
                               bool on, int glyph);
    bool   isPressed(const SDL_Rect& box) const;
    // A finger, a mouse, or the Wii U's own screen. False where there is a
    // pad and nothing else, and a hit zone is a wasted list entry.
    bool   hasPointer() const;
    // Whether the strip at the foot of the screen is worth its height.
    bool   hintBarShown() const;
    // Tells the system what is playing, so a lock screen has something to
    // show and its buttons have somewhere to go.
    void   publishNowPlaying();
    void   handleTransport();
    // Under the transport: the rest of the playlist, or the words. One
    // swipe apart, because a phone has the room for one at a time.
    enum class NowPlayingPanel { Queue, Lyrics };
    void   drawQueuePanel(int x, int top, int width, int bottom);
    void   drawLyrics(int x, int top, int width, int bottom);
    void   drawPanelDots(int cx, int y);
    void   loadLyrics(const JfItem& track);
    void   drawSeekFlash();
    void   drawMusicTabs(int y);
    void   drawTrackList();
    void   drawNowPlaying();
    void   handleNowPlayingAction(Action action);

    // ---- flow ----
    void startup();                  // session restore or discovery
    void beginSignIn(const std::string& serverUrl);
    void pollQuickConnect();
    void loadLibraries();
    void loadLibraryItems(int libraryIndex);
    void rebuildSidebar();
    void switchSource(MediaSource source);
    void drawBottomBar();
    void drawServerRow(int y);
    // ---- the Servers screen, and everything that sets one up -----------
    // One row list behind the whole screen, so drawing, tapping and the
    // stick cannot disagree.
    struct ServerRow {
        enum class Kind { Heading, Saved, Found, AddByAddress, OpenSettings };
        Kind        kind = Kind::Saved;
        int         index = 0;      // into savedServers_ or found_
        std::string title;
        std::string subtitle;
        std::string note;
    };
    std::vector<ServerRow> serverRows() const;
    int  nextServerRow(const std::vector<ServerRow>& rows, int from,
                       int step) const;
    void drawServers();
    void handleServersAction(Action action);
    void revealServerRow();
    // Looks for servers on this network without taking the screen over.
    void startDiscovery();
    // Reaches a profile by whichever of its addresses answers first, then
    // signs in or picks a live session back up.
    void connectTo(const JfSavedServer& profile);
    void openEditSheet(int savedIndex);
    std::string manualUrl() const;
    std::string manualHost_;
    // Optional: a proxied server answers on the protocol's own port, and
    // naming one there is how you fail to reach it.
    std::string manualPort_;
    bool        manualSecure_ = BJ_HAS_TLS;
    void closeSheet();
    void keepEditedProfile();
    // The rows of whichever sheet is open, built the same way as the list.
    struct SheetRow {
        enum class Kind {
            Heading, Note,
            ManualScheme, ManualHost, ManualPort, ManualGo,
            SignInUser, SignInPassword, SignInGo, SignInCode, SignInRetryCode,
            EditName, EditFace, EditTint, EditEndpoint, EditAddEndpoint,
            EditSeerrMode, EditSeerrAddress, EditSignOut, EditForget, EditDone
        };
        Kind        kind = Kind::Note;
        int         index = 0;
        std::string label;
        std::string value;
    };
    std::vector<SheetRow> sheetRows() const;
    int  nextSheetRow(const std::vector<SheetRow>& rows, int from,
                      int step) const;
    void drawSheet();
    void handleSheetAction(Action action);
    void activateSheetRow(const SheetRow& row);
    void beginQuickConnect();
    void submitCredentials();
    void forgetSavedServer(int index);
    // The state for one sideways row, remembered between frames. `key` is
    // any number unique to that row on that screen.
    Shelf& shelfFor(int key, const SDL_Rect& rect, float maxOffset);
    // Carries a flick on after the finger lifts, and keeps every shelf
    // inside its own bounds.
    void   pumpShelves();
    // Which shelf a touch landed on, or -1. Only rows drawn last frame
    // count, so leaving a screen does not leave its rows tappable.
    int    shelfAt(int x, int y) const;
    void showServers();
    // An x, drawn rather than borrowed from a font, for the same reason the
    // chevron is.
    void drawCross(const SDL_Rect& box, Color c);
    std::string activeServerName() const;
    // Signed in, but the libraries request never got an answer: the server
    // is off or out of reach, which is not the same as having nothing.
    bool serverUnreachable() const;
    void drawServerUnreachable();
    std::string libraryError_;
    // Saved servers found at an address they were not saved under.
    void foldInMovedServers();
    // Whether discovery heard this saved server at one of its other
    // addresses.
    bool answersElsewhere(const std::string& url) const;
    // Back to a saved server by any of its addresses.
    void reconnect(const std::string& url);
    // The server that stopped answering, while discovery looks for it.
    std::string pendingReconnect_;
    // Who the request server is signed in as, and where, in one line.
    std::string requestServerSummary() const;
    // Checks the address and account on a copy, so a failure leaves the
    // live client alone, and keeps them only if they work.
    void saveRequestServer();
    // Pushes the playback choices down to the client that builds
    // the stream URL.
    void applyStreamPrefs();
    // Tries Seerr beside the library, as the same account. Silent.
    void tryRequestServerBesideJellyfin();
    void beginRequestServer();
    void commitRequestServer();
    void pollRequestQuickConnect();
    void loadIcons();
    void drawIcon(SDL_Texture* icon, const SDL_Rect& box, Color tint,
                  bool recolor, int inset = 16);
    // At its own aspect rather than squared off: most brand marks are
    // wordmarks and a squeezed one is unreadable.
    void drawIconFitted(SDL_Texture* icon, const SDL_Rect& box, Uint8 alpha = 255);
    bool handleSidebarNav(Action action, bool canLeave);
    bool handleServiceTabs(Action action);
    void updateLayoutSize();
    // Keeps the window size in settings so it comes back where it was left.
    void rememberWindowSize();
    void loadDiscover();
    void loadRequests(int filter);
    void openSidebarEntry(int index);
    void loadHome();
    void handleHomeAction(Action action);
    // True when the sidebar's Search entry is the one selected.
    bool onSearchScreen() const;
    // Inside something rather than at the top of a library.
    bool drilledIn() const { return drill_ || !navStack_.empty(); }
    void beginDrill();
    bool endDrill();
    void openDetailSeries();
    void beginSearch();
    // Ours, because SDL_StartTextInput raises the console's own and takes
    // the app down with it.
    void drawKeyboard();
    // A pad gets the drawn keyboard; a real one does not.
    bool onScreenKeyboardWanted() const;
    // Text is being entered, by either route: the drawn grid, or the
    // device's own keyboard with the field showing what it types.
    bool textEntryOpen() const { return keyboardOpen_ || typingDirect_; }
    void handleKeyboardAction(Action action);
    void runSearch(const std::string& term);
    void openDetail(int itemIndex);
    // The same page for a record that is not in the current list, such as
    // one reached through More Like This.
    void openDetailItem(const JfItem& item);
    void leaveDetail();
    void startPlayback(const JfItem& item, bool fromStart);
    void stopPlayback();
    JellyfinClient::PlayMethod currentPlayMethod() const;
    void handlePlayerAction(Action action);
    // Audio, subtitle and version selection, over the picture.
    void drawPlayerMenu();
    void handlePlayerMenuAction(Action action);
    // Which of Audio, Subtitles and Version this item actually offers.
    std::vector<int> playerMenuTabs() const;
    int  playerMenuOptionCount(int tab) const;
    void applyPlayerMenuChoice(int tab, int row);
    // Restarts the stream at the current position with different tracks.
    void restartPlaybackWithTracks();
    void loadSubtitleTrack(int streamIndex);
    void drawSubtitles(const SDL_Rect& video, int bandTop);
    // Seeking restarts the stream at an offset, so repeated presses are
    // gathered up and applied once the viewer stops pressing.
    void seekBy(int deltaSeconds);
    void applyPendingSeek();
    // Called once when a film or episode reaches its end.
    void handlePlaybackEnded();
    // Pulls the frame that is due, converts it, and uploads it to the video
    // texture. Returns false when nothing new was ready.
    bool updateVideoTexture();
    void logPlaybackStats();

    // Set when the video textures are made: true if the renderer takes YUV
    // planes and converts on the GPU, false if we convert to RGB ourselves.
    bool videoUploadsYuv_ = false;

    // Drill in and out of a series.
    void enterItem(int itemIndex);
    void loadSeasons(const std::string& seriesId, const std::string& title);
    // A collection, an album, or anything else that is a bag of items.
    void loadFolder(const std::string& folderId, const std::string& title);
    void loadEpisodes(const std::string& seriesId, const std::string& seasonId,
                      const std::string& title);
    void pushCurrentLevel();
    bool popLevel();                  // false when already at the top
    std::string breadcrumb() const;
    void signOut();

    // ---- drawing ----
    void draw();
    void drawChrome();               // top bar and bottom hints
    void drawConnecting();
    void drawBrowse();
    void drawHome();
    // Tiles across a home row, from the width actually available.
    int  homeColumns() const;
    // Pixel height of one row, tile plus its title and labels.
    int  homeRowHeight(size_t row) const;
    void clampHomeScroll();
    void revealSettingsRow();
    // Opens Settings, remembering what to go back to: the library behind it
    // on a signed in session, the Servers list when there is none.
    void showSettings(Screen from);
    // Puts the focus on whatever a drag left on screen, so the first press
    // after a scroll carries on from there instead of snapping back.
    void realignFocus();
    void drawSearch();
    void drawSidebar();
    // What is playing, at the foot of the sidebar, whenever the page showing
    // is not the player itself.
    void drawMiniPlayer(int top);
    // Which home row covers this height, or -1 above and below them all.
    int  homeRowAt(int y) const;
    // One tile plus its gap, the distance the pad moves a row by.
    int  homeTileStride() const;
    // The sidebar as a drawer, drawn after the page because it covers it.
    void drawDrawer();
    void drawSettings();
    // Built each frame. The first page is short; anything that only matters
    // once a choice is made lives on a page of its own behind one row.
    enum class SettingAction {
        Heading,                 // a divider, not something to land on
        Profile,                 // who is watching: region, services, key
        JellyfinServer, JellyfinAccount,
        RequestSetup,            // opens the request server page
        RequestAlongside, RequestPaired, RequestElsewhere,
        RequestAddress, RequestUser, RequestPassword, RequestSave,
        Display, VideoMode, Playback,
        PlaybackMore,            // opens the playback page
        VideoBitrate, Framerate,
        AudioFormat, AudioBitrate, VideoAudioWhenLocked, AutoplayNext,
        Diagnostics, DiagnosticsNote, About,
    };
    enum class SettingsPage { Main, Requests, Playback };
    struct SettingsEntry {
        SettingAction action;
        std::string   label;
        std::string   value;
        std::string   hint;
        bool          indented = false;
        // -1 when the row is not one of a choice.
        int           radio = -1;
        // An on and off row, drawn as a switch rather than a radio.
        bool          toggle = false;
    };
    std::vector<SettingsEntry> settingsRows() const;
    void openSettingsPage(SettingsPage page);
    // False on the first page, where there is nothing to go back to.
    bool closeSettingsPage();
    const char* settingsPageTitle() const;
    // Headings are drawn but not landed on, so moving steps over them.
    int  nextSettingsRow(const std::vector<SettingsEntry>& rows,
                         int from, int step) const;
    void drawAbout();
    void handleSettingsAction(Action action);
    void switchServer();
    void useInputScheme(InputScheme scheme);
    void drawHints(const std::string& text, int x, int y);
    void drawHintButtons(const std::string& text, int x, int y);
    void drawTile(const JfItem& item, const SDL_Rect& tile, bool focused);
    // One sideways row: heading, tiles, captions, hit zones and the momentum
    // that carries a flick. Returns the height it used.
    int  drawShelf(const HomeRow& row, int key, int y, int left,
                   int available, int tileWidth, bool rowFocused,
                   HitZone::Kind zoneKind, const ShelfStyle& style);

    // Which list a profile row opens. Declared here because the methods
    // below take one.
    enum class PickerFor { None, Region, Service };

    void drawProfile();
    void handleProfileAction(Action action);
    void showProfile(Screen from);
    void revealProfileRow();
    void configureWatch();
    void openPicker(PickerFor what);
    void drawPicker();
    void handlePickerAction(Action action);
    void toggleService(const WatchProvider& provider);
    void loadDetailWatch(const JfItem& item);
#if BJ_HAS_SERVICES
    int  drawWhereToWatch(int x, int y, int width);
#endif

    void drawSearchScreen();
    void handleSearchAction(Action action);
    // Collects what came back into the four groups, dropping anything the
    // library already has from the ones below it.
    void regroupSearch(const std::vector<JfItem>& library,
                       const std::vector<JfItem>& elsewhere);
    void searchTyped(const std::string& term);
    // One button in a touch action row.
    void drawDetail();
    // Returns the height it used, or 0 where the item has no backdrop.
    int  drawDetailHero(bool stacked);
    // Each returns the height it finished at, so the page can stack them.
    int  drawFactRow(int x, int y, int width);
    // Play, trailer, favorite and watched, as icons.
    int  drawDetailActions(int x, int y, int width);
    int  drawCastShelf(int top);
    int  drawSimilarShelf(int top);
    // The record above its tracks. Returns the height it used.
    int  drawAlbumHeader(int top, int left, int width);
    // What the dashboard allows, which is what SDL enumerates.
    std::vector<SDL_DisplayMode> videoModes() const;
    std::string videoModeLabel() const;

    int  trackHeaderHeight();

    // The row of circles under a title. Built once and read by both the
    // drawing and the stick, because two copies of a list drift.
    struct DetailDeed {
        const char*   icon  = nullptr;
        const char*   label = "";
        Action        action = Action::None;
        HitZone::Kind kind  = HitZone::Kind::Action;
        bool          primary = false;
        bool          lit     = false;
        SDL_Texture*  image   = nullptr;   // drawn instead of `icon`
    };
    static constexpr int kMaxDetailDeeds = 6;
    int  detailDeeds(DetailDeed* out) const;
    void activateDetailDeed(const DetailDeed& deed);
    void toggleDetailFavorite();
    void toggleDetailWatched();
    void requestDetailItem();
    int  detailActionFocus_ = 0;
    // Worked out by updateLayoutSize on a handheld, where the frame is
    // scaled rather than given a logical size.
    int  androidUnitsW_ = 0;
    int  androidUnitsH_ = 0;
    void clampDetailScroll();

    // ---- up next ----------------------------------------------------------
    // Between one episode and the next: what comes after, and when it starts
    // on its own. The picture is gone by then, which also suits the Wii U,
    // where nothing can be drawn over video.
    JfItem   upNext_;
    bool     upNextShown_      = false;
    uint64_t upNextDeadlineMs_ = 0;   // 0 waits to be asked
    // Any button at all. Two hours without one and the next episode waits,
    // because whoever was watching is probably asleep.
    uint64_t lastInputMs_      = 0;
    static constexpr uint64_t kUpNextCountdownMs = 15000;
    static constexpr uint64_t kStillWatchingMs   = 2ull * 60 * 60 * 1000;
    void playUpNext();
    void cancelUpNext();
    void drawUpNext();

    // The series' remembered tracks, held from the start of an episode
    // until the server says which streams it has.
    TrackChoice pendingTracks_;
    bool        pendingTracksSet_ = false;
    // Writes down what is playing now as this series' choice.
    void rememberTracks();
    // True when the remembered subtitles were applied, or deliberately off.
    bool applyRememberedSubtitles(const JellyfinClient::PlaybackPlan& plan);

    void drawPlayer();
    void drawToast();
    void drawDebugOverlay();

    void toast(const std::string& message);

    // Writes the current frame to DataDir()/screenshots, which is the only
    // way to see what a console actually drew.
    void saveScreenshot();
    bool writeScreenshot(const std::string& path);

    // Grid geometry, derived once per frame from the logical size.
    struct GridMetrics {
        int columns;
        int tileWidth, tileHeight;
        int gapX, gapY;
        int originX, originY;
        int visibleRows;
    };
    GridMetrics gridMetrics() const;
    void        clampGridScroll();     // retargets the scroll for itemIndex_
    void        updateScroll();        // eases toward the target, once a frame

    // ---- state ----
    SDL_Window*   window_   = nullptr;
    SDL_Renderer* sdl_      = nullptr;
    Renderer      render_;

    JellyfinClient           client_;
    SeerrClient              seerr_;

    // Which service the sidebar and grid are showing. Seerr only appears
    // once seerr.txt names one.
    MediaSource              activeSource_ = MediaSource::Jellyfin;
    // The fixed bar: tabs 0..N-1 are services, N is the gear.
    SDL_Texture*             iconJellyfin_ = nullptr;
    SDL_Texture*             iconSeerr_    = nullptr;
    // Required where their data is shown, and the way to a title's page.
    SDL_Texture*             iconTmdb_     = nullptr;
    // The transport row on the Now Playing screen.
    SDL_Texture*             iconMenu_     = nullptr;
    // The detail page's facts and actions.
    SDL_Texture*             iconTomato_   = nullptr;

    // Pinned where there is width, a drawer over the top where there is not.
    bool                     sidebarDocked_ = true;
    bool                     drawerOpen_    = false;
    float                    drawerPx_      = 0.0f;
    int                      contentLeft_   = 0;
    // Where the sidebar itself is drawn, which is off the left edge while
    // the drawer is shut.
    int                      sidebarX_      = 0;
    // A drag that began on the left edge is opening the drawer, not
    // scrolling whatever happens to be under it.
    bool                     edgeSwipe_     = false;
    // Which shelf a sideways drag started on, so it is that row that moves
    // and not whichever one the finger ends over.
    std::map<int, Shelf>     shelves_;
    int                      pointerShelf_ = -1;
    uint64_t                 frameCount_   = 0;

    // An address typed with no scheme. Kept rather than guessed: guessing
    // puts a plain request in front of a server that only answers TLS.

    bool                     bottomBarFocused_ = false;
    int                      bottomTab_ = 0;
    int                      bottomRow_ = 1;   // 0 server, 1 services
    // What the server thinks is like the item being looked at, fetched
    // behind the detail screen and empty until it lands.
    std::vector<JfItem>      detailSimilar_;
    // Tile the stick is on, or -1 for the page, where the buttons mean
    // what they always mean. Without a pointer there is no other way in.
    int                      detailSimilarFocus_ = -1;

    // ---- search ---------------------------------------------------------
    // Grouped by what can be done with them, in draw order. An empty group
    // is not in the list at all.
    std::vector<HomeRow>     searchRows_;
    int                      searchRow_ = 0;      // which group has focus
    bool                     searchOnField_ = true;
    float                    searchScrollPx_ = 0.0f;
    bool                     searchFollow_   = false;   // focus moved; bring it on screen
    float                    searchMaxScrollPx_ = 0.0f;
    // Typed but not yet asked about: the question waits for a pause.
    std::string              searchPending_;
    uint64_t                 searchDueMs_ = 0;
    // What the results on screen belong to, so a reply to an older question
    // can be dropped.
    std::string              searchAsked_;
    int                      searchSerial_ = 0;
    int                      searchWaiting_ = 0;   // backends still to answer
    std::string              searchLibraryError_;
    std::string              searchRequestError_;
    // What each backend last said, kept apart so one answering late does not
    // wipe out what the other already gave.
    std::vector<JfItem>      searchLibrary_;
    std::vector<JfItem>      searchElsewhere_;

    // ---- the profile screen ------------------------------------------------
    struct ProfileRow {
        enum class Kind { Heading, Note, Name, Region, Service, AddService,
                          TmdbKey, Servers, Done };
        Kind        kind = Kind::Note;
        int         index = 0;      // into the profile's services
        std::string label;
        std::string value;
    };
    std::vector<ProfileRow> profileRows() const;
    int   profileRow_ = 0;
    float profileScrollPx_ = 0.0f;
    float profileMaxScrollPx_ = 0.0f;
    int   profileViewHeight_ = 0;
    std::vector<int> profileRowTop_;
    std::vector<int> profileRowHeight_;
    // Where Back goes, the same way Settings remembers it.
    Screen profileFrom_ = Screen::Home;

    // Every service, or every region. Too long for a menu.
    PickerFor              picker_ = PickerFor::None;
    int                    pickerRow_ = 0;
    float                  pickerScrollPx_ = 0.0f;
    float                  pickerMaxScrollPx_ = 0.0f;
    bool                   pickerAll_ = false;   // past the popular ones
    bool                   pickerBusy_ = false;
    std::string            pickerError_;
    std::vector<WatchProvider> pickerProviders_;
    std::vector<WatchRegion>   pickerRegions_;

    WatchClient            watch_;
    // Fetched behind the detail page, for the title on it.
    WatchAvailability      detailWatch_;
    std::string            detailWatchFor_;   // which tmdbId it belongs to
    // The list the viewer came from, and the trail through More Like This.
    // Back follows these rather than assuming Browse.
    Screen                   lastList_ = Screen::Browse;
    std::vector<JfItem>      detailStack_;
    // The record itself, behind its track list: the tracks carry the album's
    // name but not its artwork, its year or the artist's backdrop.
    JfItem                   curAlbum_;
    // How far down the detail page has been pushed, and how tall it turned
    // out to be, measured as it drew.
    float                    detailScrollPx_ = 0.0f;
    int                      detailHeight_   = 0;

    std::vector<JfSavedServer> savedServers_;
    int                      serversRow_ = 0;
    float                    serversScrollPx_ = 0.0f;
    float                    serversMaxScrollPx_ = 0.0f;
    std::vector<int>         serversRowTop_;
    std::vector<int>         serversRowHeight_;
    int                      serversViewHeight_ = 0;

    // A panel over the Servers list, not a screen of its own.
    enum class ServerSheet { None, Manual, SignIn, Edit };

    // Every address in the app is entered here, split into its three
    // parts: a console keyboard makes "http://192.168.1.10:8096" a long
    // walk.
    enum class AddressFor { NewServer, Endpoint, ProfileSeerr, RequestServer };
    void openManualSheet(AddressFor purpose, const std::string& seed,
                         ServerSheet back);
    void commitManualSheet();
    void seedManualFrom(const std::string& url);
    AddressFor  manualFor_    = AddressFor::NewServer;
    ServerSheet manualReturn_ = ServerSheet::None;

    ServerSheet              sheet_ = ServerSheet::None;
    int                      sheetRow_ = 0;
    float                    sheetScrollPx_ = 0.0f;
    float                    sheetMaxScrollPx_ = 0.0f;
    int                      sheetViewHeight_ = 0;
    std::vector<int>         sheetRowTop_;
    std::vector<int>         sheetRowHeight_;
    // The profile being edited, and where it came from. An index of -1 is
    // one that has not been kept yet.
    JfSavedServer            editProfile_;
    int                      editIndex_ = -1;
    // Which endpoint of the profile is being typed into, or -1 for a new one.
    int                      editEndpoint_ = -1;

    // Both ways at once: a code where the server has Quick Connect on, and
    // a name and password underneath it.
    bool                     signInQuickConnect_ = true;
    bool                     signInBusy_ = false;
    std::string              signInUser_;
    std::string              signInPassword_;
    int                      sidebarScroll_ = 0;
    int                      sidebarVisibleRows_ = 0;   // measured in the draw
    float                    settingsScrollPx_ = 0.0f;
    float                    settingsMaxScrollPx_ = 0.0f;
    // Where each settings row sat last frame, in content space, so a
    // controller can scroll the list to whatever it just moved onto.
    std::vector<int>         settingsRowTop_;
    std::vector<int>         settingsRowHeight_;
    int                      settingsViewHeight_ = 0;
    // The home screen is showing Seerr's rows rather than the library's.
    bool                     showingSeerr_ = false;
    WorkerPool               pool_{ 4 };
    std::unique_ptr<ArtCache> art_;

    Screen screen_ = Screen::Connecting;
    bool   running_ = true;

    // Connecting / status
    std::string statusLine_ = "Starting up";
    std::string errorLine_;

    // What answered the last look around the network, and whether one is
    // happening now.
    std::vector<JfServer>  servers_;
    std::atomic<bool> discovering_{ false };

    // Sign-in
    std::string quickConnectCode_;
    // Quick Connect against the request server, which runs alongside the
    // Jellyfin one rather than replacing it.
    std::string seerrCode_;
    uint64_t    seerrPollAtMs_ = 0;
    uint64_t    seerrDeadlineMs_ = 0;
    std::atomic<bool> seerrPollInFlight_{ false };
    // So the silent attempt is made once per run, not once per visit.
    bool seerrAutoTried_ = false;
    std::string seerrPairedWith_;
    // What the form under "my own request server" has collected so far.
    std::string seerrFormAddress_;
    std::string seerrFormUser_;
    std::string seerrFormPassword_;
    std::string signInServerName_;
    uint64_t    nextPollMs_ = 0;
    uint64_t    signInDeadlineMs_ = 0;
    std::atomic<bool> pollInFlight_{ false };

    // Browse
    std::vector<JfLibrary>    libraries_;
    std::vector<SidebarEntry> sidebar_;
    int  libraryIndex_ = 0;      // index into sidebar_, not libraries_
    bool sidebarFocused_ = true;

    // How the grid is ordered and what it leaves out. Kept across libraries,
    // so a viewer who wants unwatched first only says so once.
    bool browseMenuOpen_   = false;
    int  browseMenuTab_    = 0;
    int  browseMenuRow_    = 0;
    int  browseSort_       = 0;    // index into JfSortOptions
    bool browseDescending_ = false;
    int  browseShow_       = 0;    // All, Unwatched, Watched, Favorites, Started
    std::string browseGenre_;      // empty means every genre

    // Discovery is one grid, not a stack of rows: which list it shows and
    // which genre it is narrowed to live here.
    int         discoverMode_ = 0;
    std::string discoverGenre_;      // the query fragment, empty for any
    std::string discoverGenreName_;
    std::vector<JfItem> discoverGenres_;
    std::string discoverGenresFor_;   // "movie" or "tv", whichever they are
    JfFilterOptions browseFilters_;
    std::string browseFiltersFor_; // the library browseFilters_ describes

    // Home
    std::vector<HomeRow> homeRows_;
    int   homeRow_ = 0;
    float homeScrollPx_       = 0.0f;
    float homeScrollTargetPx_ = 0.0f;
    std::atomic<bool> homeLoading_{ false };

    // Settings
    Settings settings_;
    int      settingsRow_ = 0;
    SettingsPage settingsPage_ = SettingsPage::Main;
    // Where the first page was, so coming back lands on the row that left.
    int      settingsMainRow_ = 0;
    float    settingsMainScrollPx_ = 0.0f;
    // A drag has moved the list away from the focus, which stays put until
    // something is pressed.
    bool     focusAdrift_ = false;
    Screen   settingsFrom_ = Screen::Home;
    // Signing out is asked twice, and only from Settings.
    bool     confirmSignOut_ = false;
    uint64_t confirmUntilMs_ = 0;   // set from kPlaybackMaxHeight at startup

    // Search
    std::string searchTerm_;
    // What the on-screen keyboard is collecting.
    // Addresses go through ManualHost and ManualPort wherever they are
    // headed; the rest are fields that are only ever one thing.
    enum class KeyboardFor { Search, ManualHost, ManualPort,
                            SignInUser, SignInPassword,
                            RequestUser, RequestPassword,
                            ServerLabel, ProfileName, TmdbKey };
    // `seed` prefills the field.
    void beginTextEntry(KeyboardFor purpose,
                        const std::string& seed = std::string());
    void commitTextEntry();
    void cancelTextEntry();
    KeyboardFor keyboardFor_ = KeyboardFor::Search;
    bool keyboardOpen_ = false;
    // A byte offset into searchTerm_, which is every field in the app.
    size_t textCaret_ = 0;
    // Real keystrokes instead of the drawn keyboard.
    bool typingDirect_ = false;
    int  keyRow_ = 0;
    int  keyCol_ = 0;
    bool keyShift_ = false;
    std::atomic<bool> searchRunning_{ false };

    // The level currently on screen.
    std::vector<JfItem> items_;
    LevelKind   curKind_ = LevelKind::Library;
    std::string curTitle_;
    std::string curParentId_;
    std::string curSeriesId_;
    std::vector<BrowseLevel> navStack_;   // levels to return to
    // A list opened from a page that is not one: a show's page, a search
    // result, a Home tile. Back from its top goes back to that page, and
    // the sidebar entry underneath (Search, say) is not what is showing.
    bool                     drill_          = false;
    Screen                   drillReturn_    = Screen::Home;

    int   itemIndex_ = 0;
    // Scroll is tracked in pixels and eased toward its target, so the grid
    // glides instead of snapping a whole row at a time.
    float gridScrollPx_       = 0.0f;
    float gridScrollTargetPx_ = 0.0f;

    // Zones being collected this frame, and what the last frame collected.
    std::vector<HitZone> zonesBuilding_;
    SDL_Rect zoneClip_{};
    bool     zoneClipped_ = false;
    std::vector<HitZone> zones_;
    bool     pointerDown_  = false;
    bool     pointerDrag_  = false;   // moved far enough to be a scroll
    int      pointerX_     = 0;       // where it went down, logical
    int      pointerY_     = 0;
    int      pointerLastY_ = 0;
    int      pointerLastX_ = 0;
    uint64_t pointerDownMs_ = 0;

    // Whether the music sections are showing in the sidebar.
    bool musicOpen_ = false;
    bool haveMusic_ = false;
    std::string musicLibraryId_;   // empty when more than one, meaning all
    int  musicSection_ = 0;

    // Fetched per track, and empty for most of them.
    std::vector<JellyfinClient::JfLyricLine> lyrics_;
    std::string lyricsForId_;
    int         lyricsRequestId_ = 0;
    NowPlayingPanel nowPlayingPanel_ = NowPlayingPanel::Queue;
    float       queueScrollPx_ = 0.0f;

    std::vector<JfItem> queue_;
    std::vector<int>    queueOrder_;
    int  queuePos_     = 0;
    bool queueShuffle_ = false;
    bool queueRepeat_  = false;
    // A press that starts on the scrub bar stays a seek even if the thumb
    // wanders, which on a bar it always does.
    bool     pointerOnSeek_ = false;
    // A drag that starts in the sidebar scrolls the sidebar, not the grid
    // beside it.
    bool     pointerOnSidebar_ = false;
    // Which way a drag went, settled once and kept for its whole length so
    // it cannot switch from scrolling to swiping half way.
    enum class DragAxis { Unknown, Vertical, Horizontal };
    DragAxis pointerAxis_ = DragAxis::Unknown;
    // What is under the finger right now, so it can be drawn as pressed.
    // A control that does not answer a touch reads as broken.
    SDL_Rect pressedRect_{};
    bool     pressed_ = false;
    // Two taps on the same edge of the picture, close enough together to be
    // one gesture. Zero is the middle, which plays and pauses instead.
    uint64_t lastTapMs_   = 0;
    int      lastTapSide_ = 0;
    // The arrows that answer a double tap, and which side they are on.
    bool     screenHeldAwake_  = false;
    // What was last handed out, so the same thing is not sent every frame.
    std::string publishedTrackId_;
    bool        publishedPlaying_ = false;
    bool        publishedCover_   = false;
    uint64_t    publishedAtMs_    = 0;
    uint64_t seekFlashUntilMs_ = 0;
    int      seekFlashSide_    = 0;
    float    sidebarDragPx_    = 0.0f;
    SDL_Rect pointerSeekBar_{};
    std::atomic<bool> itemsLoading_{ false };

    // Paging. pageNext_ is zero once the server has nothing more.
    // Told which listing it is fetching for when it is called rather than
    // when it is made, so a listing returned to still pages.
    std::function<void(int page, int requestId)> pageLoader_;
    int  pageNext_  = 0;
    int  pageTotal_ = 0;    // what the server says it holds, 0 when unknown
    std::atomic<bool> pageLoading_{ false };
    // Bumped on every library switch; a late reply with a stale id is dropped
    // so fast d-pad scrolling cannot show the wrong library's contents.
    int  itemsRequestId_ = 0;
    std::string fontDir_;

#if defined(__WIIU__)
    InputScheme inputScheme_ = InputScheme::Nintendo;
#elif defined(_XBOX)
    InputScheme inputScheme_ = InputScheme::Xbox;
#elif BJ_HANDHELD
    // No pad is attached and none is coming, so start where it will end up.
    InputScheme inputScheme_ = InputScheme::Touch;
#else
    InputScheme inputScheme_ = InputScheme::Keyboard;
#endif

    // Kept for the session, or moving along the sidebar refetches every
    // time. The first page only, and where the rest continues from.
    struct CachedListing {
        std::vector<JfItem> items;
        int nextPage = 0;
        int total    = 0;
    };
    std::map<std::string, CachedListing> itemsCache_;

    // Detail
    JfItem detailItem_;

    // Playback
    std::unique_ptr<Player> player_;

    // One thread per core the streaming and decoding threads are not using.
#if defined(__WIIU__)
    Nv12Converter videoConverter_{ 2 };
#elif defined(_XBOX) && !defined(_XENON)
    Nv12Converter videoConverter_{ 1 };
#else
    Nv12Converter videoConverter_{ 3 };
#endif
    // In rotation: locking one the GPU is still reading blocks for a flat
    // 17ms whatever its size, so each frame writes to a different one.
    static constexpr int kVideoTextureCount = 3;
    SDL_Texture*  videoTextures_[kVideoTextureCount] = { nullptr, nullptr, nullptr };
    int           videoTextureIndex_ = 0;
    SDL_Texture*  videoTexture_ = nullptr;   // the one holding the newest frame
    // Converted here, then copied in one go. Writing straight into mapped
    // texture memory costs 19ms a frame against 14ms into ordinary RAM.
    std::vector<uint8_t> videoStaging_;

    // Channel byte offsets for the texture format actually in use.
    PixelBytes videoBytes_;

    // The frame currently on screen. Held rather than drawn immediately
    // because the GPU path samples it during drawing, not before.
    Nv12Frame     currentVideoFrame_;
    bool          haveVideoFrame_ = false;
#ifdef __WIIU__
    // Draws video straight from the decoder's planes, skipping the color
    // conversion and SDL's texture upload entirely.
    Gx2Video      gx2Video_;
    bool          gx2Ready_ = false;
#endif
    int           videoWidth_   = 0;
    int           videoHeight_  = 0;
    JfItem        playingItem_;

    // Track selection. -1 means whatever the server chose, and for subtitles
    // it also means none once the menu has been opened.
    JellyfinClient::PlaybackPlan playPlan_;
    int  playSourceIndex_   = 0;
    int  playAudioIndex_    = -1;
    int  playSubtitleIndex_ = -1;
    bool playerMenuOpen_    = false;
    int  playerMenuTab_     = 0;
    int  playerMenuRow_     = 0;
    std::vector<JellyfinClient::JfCue> subtitleCues_;
    int  subtitleCueHint_   = 0;   // where the last lookup landed
    std::atomic<bool> subtitlesLoading_{ false };
    int  subtitleRequestId_ = 0;
    uint64_t      controlsUntilMs_ = 0;   // on-screen controls auto-hide
    uint64_t      lastProgressReportMs_ = 0;
    double        seekTargetSeconds_ = -1.0;
    bool          endHandled_ = false;
    uint64_t      seekApplyAtMs_ = 0;

    // Rolling playback cost, for hardware no profiler can attach to.
    int      statFrames_    = 0;
    double   statConvertMs_ = 0.0;
    double   statUploadMs_  = 0.0;
    uint64_t statLastLogMs_ = 0;
    double   statPresentMs_ = 0.0;
    // Per main-loop-iteration, as opposed to per video frame: how long the UI
    // took to draw and how long the present blocked waiting for a vblank.
    int      statLoops_       = 0;
    double   statDrawMs_      = 0.0;
    double   statPresentSumMs_ = 0.0;

    // Toast
    std::string toastText_;
    uint64_t    toastUntilMs_ = 0;

    // False while the console has taken the foreground away (HOME menu). The
    // app must stop drawing until it gets the foreground back.
    bool foreground_ = true;

    // Held open as they appear, so any of them can be picked up at any time.
    std::vector<SDL_GameController*> controllers_;

    Action   heldDirection_ = Action::None;
    uint64_t heldNextRepeatMs_ = 0;
    // Which sticks currently read as a direction, kept apart from the d-pad
    // so releasing one does not cancel the other.
    Action   stickDirection_ = Action::None;
    Action   dpadDirection_  = Action::None;

    bool showDebug_ = false;
    int  screenshotCounter_ = 0;

    // What the sidebar is allowed this frame, settled in updateLayoutSize
    // along with the rest of the layout.
    int  sidebarWidth_ = 300;
    int  logicalW_ = 1280;
    int  logicalH_ = 720;
};
