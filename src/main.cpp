// SPDX-License-Identifier: GPL-2.0-or-later

// main.cpp: window, renderer, and the frame loop.
//
// The Wii U's SDL port drives ProcUI itself, so nothing here knows which
// machine it is on.

#include <SDL.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/log.h"
#include "core/features.h"
#include "core/platform.h"
#include "core/settings.h"
#include "ui/app.h"
#include "ui/image_load.h"

namespace {

// The console outputs 720p; everything is laid out in these coordinates and
// SDL scales to whatever the window actually is on a desktop.
constexpr int kLogicalWidth  = 1280;
constexpr int kLogicalHeight = 720;

#if defined(_XENON)
// The same height in a 4:3 frame, for a console set to a standard television.
// Laying out 16:9 there spends a quarter of the screen on letterboxing before
// the picture is drawn at all.
constexpr int kLogicalWidth43 = 960;
#endif

}  // namespace

// C linkage, as SDL_main.h requires. Without it the CRT cannot find main by
// name and links whichever plain main it does find, which on one build was
// FFmpeg's softfloat self-test.
extern "C" int main(int argc, char** argv)
{
    // Before anything else, so the debug channel shows the title is alive even
    // if the next line is what kills it. Log::Write works without Log::Init.
    LOGF("[boot] %s %s starting", kAppName, kAppVersion);

    // The 360's CRT hands main no command line, so argv is null there. This
    // takes no arguments in any case.
    (void)argc;
    (void)argv;

    Platform::Init();
    Log::Init();
    LOGF("[boot] data=%s assets=%s",
         Platform::DataDir().c_str(), Platform::AssetDir().c_str());
    LOGF("[boot] data directory is %s",
         Platform::FileExists(Platform::DataDir()) ? "there" : "MISSING");

    // Before SDL_Init, the only time either is read. Android parks the loop
    // and pauses the audio device separately; music has to survive both.
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE_PAUSEAUDIO, "0");

    // Otherwise the system finishes the activity instead of climbing out a
    // level. Trapping it makes the app responsible for closing itself.
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) != 0) {
        LOGF("[boot] SDL_Init failed: %s", SDL_GetError());
        return 1;
    }

    if (!Image::Init()) {
        LOGF("[boot] the image backend would not start: %s", Image::LastError());
        SDL_Quit();
        return 1;
    }

    Settings settings;
    settings.load();
    // Before anything else decides whether it has something to say.
    Log::SetVerbose(settings.diagnostics);

#ifdef __WIIU__
    // Which screens to draw to. Drawing to both costs a second scan out per
    // frame, which mattered while the CPU was converting video and does not
    // now that the GPU does it.
    Uint32 windowFlags = SDL_WINDOW_FULLSCREEN;
    switch (settings.display) {
        case Settings::Display::TvOnly:
            windowFlags |= SDL_WINDOW_WIIU_TV_ONLY;
            break;
        case Settings::Display::GamepadOnly:
            windowFlags |= SDL_WINDOW_WIIU_GAMEPAD_ONLY;
            break;
        case Settings::Display::TvAndGamepad:
            break;   // the port's default is both
    }
    LOGF("[boot] display mode: %s",
         settings.display == Settings::Display::TvOnly ? "TV only"
       : settings.display == Settings::Display::GamepadOnly ? "GamePad only"
       : "TV and GamePad");
#elif defined(_XBOX)
    // One screen, and it is a television.
    const Uint32 windowFlags = SDL_WINDOW_FULLSCREEN;
#else
    Uint32 windowFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (settings.fullscreen) windowFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#endif

    int windowW = kLogicalWidth;
    int windowH = kLogicalHeight;

#if defined(_XBOX) && !defined(_XENON)
    // The dashboard writes the video mode to the EEPROM and SDL reports it
    // as the desktop mode. Asking for a fixed size instead draws a frame the
    // size of the request into whatever signal the setting actually is.
    {
        // The tallest mode the dashboard allows that this machine will
        // actually run, which is the same list Settings offers.
        const int count = SDL_GetNumDisplayModes(0);
        int bestW = 0, bestH = 0;
        bool chosen = false;
        for (int i = 0; i < count; ++i) {
            SDL_DisplayMode mode;
            if (SDL_GetDisplayMode(0, i, &mode) != 0) continue;
            if (mode.w <= 0 || mode.h <= 0) continue;
            if (BJ_VIDEO_MODE_MAX_H && mode.h > BJ_VIDEO_MODE_MAX_H) continue;
            if (mode.h > bestH) { bestW = mode.w; bestH = mode.h; }
            if (mode.w == settings.videoModeW &&
                mode.h == settings.videoModeH) {
                windowW = mode.w;
                windowH = mode.h;
                chosen  = true;
            }
        }
        if (!chosen && bestH > 0) { windowW = bestW; windowH = bestH; }
        LOGF("[boot] video mode %dx%d, %s", windowW, windowH,
             chosen ? "chosen in settings" : "the dashboard's best");
    }
#endif
#if defined(_XENON)
    // The 360 letterboxes a widescreen frame into a 4:3 set rather than the
    // other way about, so match the set and the layout fills it.
    if (!Platform::DisplayIsWidescreen()) windowW = kLogicalWidth43;
#endif
#if !defined(__WIIU__) && !defined(_XBOX)
    if (settings.windowWidth > 0 && settings.windowHeight > 0) {
        windowW = settings.windowWidth;
        windowH = settings.windowHeight;
    }
#endif

    // The platform's name belongs in the app's own title bar, where it is
    // deliberate. In the Dock and the window chrome it just looks like a
    // build that escaped.
#if defined(__WIIU__) || defined(_XBOX)
    const char* const windowTitle = kAppTitle;
#else
    const char* const windowTitle = "Butter and Jelly";
#endif

    SDL_Window* window = SDL_CreateWindow(
        windowTitle,
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        windowW, windowH, windowFlags);
    if (!window) {
        LOGF("[boot] SDL_CreateWindow failed: %s", SDL_GetError());
        Image::Quit();
        SDL_Quit();
        return 1;
    }

#if !defined(__WIIU__) && !defined(_XBOX)
    // The sidebar alone is 300 wide and the grid needs room beside it, so
    // below this the layout has nowhere left to go.
    SDL_SetWindowMinimumSize(window, 960, 540);
    if (settings.windowX != 0 || settings.windowY != 0) {
        SDL_SetWindowPosition(window, settings.windowX, settings.windowY);
    }
#endif

    const Uint32 rendererFlags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC;
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, rendererFlags);
    if (!renderer) {
        // Software is slow but still usable, and beats refusing to start.
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        LOGF("[boot] SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        Image::Quit();
        SDL_Quit();
        return 1;
    }

    // Linear filtering everywhere: artwork is fetched at one size and drawn at
    // another, and point sampling shows it.
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");

    // A finger takes the same path as a mouse. SDL defaults this on, and the
    // whole touch layer stops working without it.
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");


    // A console has one fixed screen, so a logical size always fits. A
    // window can be any size, and lays itself out to the real one.
#if defined(__WIIU__)
    SDL_RenderSetLogicalSize(renderer, kLogicalWidth, kLogicalHeight);
#endif

    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(renderer, &info) == 0) {
        int outW = 0, outH = 0;
        SDL_GetRendererOutputSize(renderer, &outW, &outH);
        LOGF("[boot] renderer=%s output=%dx%d formats=%u",
             info.name ? info.name : "?", outW, outH,
             (unsigned)info.num_texture_formats);
        // Whether NV12 appears here decides how decoded video reaches the
        // screen: straight into a texture, or through a color conversion
        // this CPU would rather not do.
        for (Uint32 i = 0; i < info.num_texture_formats; ++i) {
            LOGV("[boot]   texture format: %s",
                 SDL_GetPixelFormatName(info.texture_formats[i]));
        }
    }
    Platform::LogVideoCapabilities();

    // Already attached pads arrive as SDL_CONTROLLERDEVICEADDED once the
    // queue is pumped, so they are all opened in one place.
    LOGF("[input] %d joystick(s) attached at start", SDL_NumJoysticks());

    int exitCode = 0;
    {
        App app;
        app.setSettings(settings);

        if (!app.init(window, renderer)) {
            LOGF("[boot] app init failed");
            exitCode = 1;
        } else {
            while (app.frame()) {
                // frame() blocks on vsync via SDL_RenderPresent.
            }
        }
        app.shutdown();
    }

    LOGF("[boot] shutting down");
    Log::Shutdown();

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    Image::Quit();
    SDL_Quit();
    return exitCode;
}
