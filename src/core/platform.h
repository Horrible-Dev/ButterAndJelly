// SPDX-License-Identifier: GPL-2.0-or-later

// platform.h: the small set of host services the portable code needs.

#pragma once

#include <cstdint>
#include <string>

#if defined(__WIIU__)
  #define BJ_PLATFORM_NAME "WiiU"
  #define BJ_PLATFORM_LONG "Wii U"
#elif defined(_XENON)
  #define BJ_PLATFORM_NAME "Xenon"
  #define BJ_PLATFORM_LONG "Xbox 360"
#elif defined(_XBOX)
  #define BJ_PLATFORM_NAME "Midway"
  #define BJ_PLATFORM_LONG "Xbox"
#elif defined(__ANDROID__)
  #define BJ_PLATFORM_NAME "Bionic"
  #define BJ_PLATFORM_LONG "Android"
#elif defined(__APPLE__)
  #define BJ_PLATFORM_NAME "Darwin"
  #define BJ_PLATFORM_LONG "macOS"
#else
  #define BJ_PLATFORM_NAME "Desktop"
  #define BJ_PLATFORM_LONG "desktop"
#endif

inline constexpr const char* kPlatformName     = BJ_PLATFORM_NAME;
inline constexpr const char* kPlatformLongName = BJ_PLATFORM_LONG;

// The same name with its article, for running text. "the Wii U", but "macOS".
#if defined(__APPLE__) || defined(__ANDROID__)
  #define BJ_PLATFORM_THE BJ_PLATFORM_LONG
#else
  #define BJ_PLATFORM_THE "the " BJ_PLATFORM_LONG
#endif
inline constexpr const char* kPlatformArticleName = BJ_PLATFORM_THE;

// Consoles only: a phone or a Mac does not wear its codename as a badge.
#if defined(__APPLE__) || defined(__ANDROID__) || \
    (!defined(__WIIU__) && !defined(_XBOX))
  #define BJ_TITLE_PREFIX ""
#else
  #define BJ_TITLE_PREFIX BJ_PLATFORM_NAME " "
#endif

// What anybody actually reads: the window title, the bar at the top, the
// About row, and the client name in the server's own device list.
inline constexpr const char* kAppTitle = BJ_TITLE_PREFIX "Butter and Jelly";

// Identity we present to Jellyfin. The server shows DeviceName in its
// dashboard and in "Devices", so make it something recognizable on a TV.
inline constexpr const char* kAppName       = BJ_PLATFORM_NAME " Butter and Jelly";
inline constexpr const char* kAppShortName  = "ButterAndJelly";
// The one place the version is written. build.gradle reads it from here.
#define BJ_APP_VERSION "0.1.7"
inline constexpr const char* kAppVersion    = BJ_APP_VERSION;

#define BJ_COPYRIGHT_YEAR "2026"
inline constexpr const char* kAppUserAgent  =
    "ButterAndJelly/" BJ_APP_VERSION " (" BJ_PLATFORM_LONG ")";

namespace Platform {

// Called once at startup, before anything touches the filesystem.
void Init();

// Directory for settings, tokens, and the artwork cache. Created on demand,
// always returned without a trailing slash.
std::string DataDir();

// Read-only assets that ship with the build (fonts, CA bundle).
std::string AssetDir();

// Path to the bundled CA certificate list, or "" when the platform has a
// usable system store.
std::string CaBundlePath();

bool FileExists(const std::string& path);
bool MakeDirs(const std::string& path);

// Paths are built with forward slashes. The Xbox 360 addresses storage by
// device and its CRT will not take a mixture. Identity everywhere else.
std::string NativePath(const std::string& path);

// Monotonic milliseconds since start. Used for polling cadence and UI timing.
uint64_t NowMs();

// Host byte order, or 0 if unknown. For a subnet-directed broadcast, which
// some stacks deliver when they drop 255.255.255.255.
uint32_t LocalIPv4();

// Empty where the machine has a working network. Otherwise what is wrong
// with it, in words worth putting in front of somebody: a console whose
// interface never came up times every address out with nothing in SO_ERROR
// to say why, which reads as the server being unreachable.
const char* NetworkFault();

#if defined(_XBOX) && !defined(_XENON)
void LogMemory(const char* when);

// Logs once, the first time free memory falls below what the build was
// budgeted for. Silent on a machine that never gets there.
void WarnIfMemoryLow(const char* where);
#endif

#if defined(_XENON)
// True when the dashboard is set to a widescreen television. The console
// scales whatever it is handed to the mode it is set to, so a 16:9 layout on
// a 4:3 set arrives letterboxed at three quarters of the height, and the
// picture inside that is smaller again. Asking lets the layout match the set.
bool DisplayIsWidescreen();
#endif

// Bits per second, or 0 where it is not a constraint. Only the Xbox 360
// answers: its wireless measures around 3.5 Mbit/s.
uint32_t LinkBitrateCeiling();

// Asks the console's H.264 block what it accepts. Nothing on a desktop.
void LogVideoCapabilities();

// Free follows the grip, subject to the owner's rotation lock. Nothing but
// a handheld can turn.
enum class Orientation { Landscape, Portrait, Free };
void SetOrientation(Orientation orientation);

// For whatever the system shows outside the app. Calling this is also what
// asks the system to keep the app running with the screen off.
void NowPlaying(const std::string& title, const std::string& artist,
                const std::string& album, double durationSeconds,
                const std::string& coverPath);
void PlaybackState(bool playing, double positionSeconds);
void PlaybackStopped();

// A film takes the whole panel, cutout included. Everything else leaves the
// status bar where it is and lays out underneath it.
void SetImmersive(bool immersive);

// A button pressed out there. Kept in step with PlaybackService.java.
enum class Transport { None = 0, Play, Pause, Next, Previous, Stop };
Transport TakeTransport();

// Where the scrubber out there was dragged to, or a negative number when it
// has not been touched since this was last asked.
double TakeSeekRequest();

}  // namespace Platform
