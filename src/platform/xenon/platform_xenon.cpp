// SPDX-License-Identifier: GPL-2.0-or-later

// platform_xenon.cpp: Xbox 360 host services.
//
// Every path and API choice here is from the XDK headers rather than from a
// machine. The places that need checking against hardware say so.

#include "core/log.h"
#include "core/platform.h"
#include "core/thread.h"

#include <xtl.h>
#include <winsockx.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

// The 360 addresses storage by device; "game:" is where the XEX launched
// from. No trailing separator: callers append "/something".
const char* kAssetRoot = "game:";

// Beside the executable, not on "cache:". That device need not be mounted on
// a console booted from the hard disk, and when it is not, every write fails
// silently. "game:" is writable when the title is launched from the disk and
// puts the settings, session and artwork next to the binary.
const char* kDataRoot = "game:\\data";

std::string g_dataDir;
std::string g_assetDir;
bool        g_ready = false;
bool        g_network = false;
// The stack started but the interface never took an address, which is what
// turns every connection into a silent timeout.
bool        g_addressless = false;
constexpr int kAddressWaitMs = 8000;
constexpr int kAddressPollMs = 250;
bool        g_wireless = false;

// Before any socket call, and with BYPASS_SECURITY: the stack comes up on
// Xbox Live's secure addressing otherwise and will not reach a LAN server.
// Here rather than Http::Init because discovery opens its own socket.
void StartNetwork()
{
    if (g_network) return;

    XNetStartupParams params;
    std::memset(&params, 0, sizeof(params));
    params.cfgSizeOfStruct = sizeof(params);
    params.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;

    int started = XNetStartup(&params);
    if (started != 0) {
        // Usually something else brought XNet up first, without the security
        // bypass this needs, and LAN packets are then dropped while every
        // call still reports success. Restart it on our terms.
        LOGF("[net] XNetStartup returned %d; restarting it", started);
        XNetCleanup();
        started = XNetStartup(&params);
    }
    LOGF("[net] XNetStartup -> %d, security bypassed", started);
    if (started != 0) return;

    WSADATA data;
    const int winsock = WSAStartup(MAKEWORD(2, 2), &data);
    if (winsock != 0) {
        LOGF("[net] WSAStartup failed: %d", winsock);
        XNetCleanup();
        return;
    }
    g_network = true;

    const DWORD link = XNetGetEthernetLinkStatus();
    g_wireless = (link & XNET_ETHERNET_LINK_WIRELESS) != 0;
    LOGF("[net] link 0x%08x%s%s%s", (unsigned)link,
         (link & XNET_ETHERNET_LINK_ACTIVE)   ? " active"   : " DOWN",
         (link & XNET_ETHERNET_LINK_WIRELESS) ? " wireless" : "",
         (link & XNET_ETHERNET_LINK_100MBPS)  ? " 100Mbps"  : "");

    // The title's interface answers PENDING until it has associated and taken
    // an address. Connecting before then does not fail: it hangs until the
    // caller's own timeout, with nothing in SO_ERROR to say why. Wireless on
    // a weak signal is where this bites, so wait for it here rather than
    // letting every address on the Servers screen time out in turn.
    XNADDR address;
    for (int waited = 0; waited < kAddressWaitMs; waited += kAddressPollMs) {
        std::memset(&address, 0, sizeof(address));
        const DWORD status = XNetGetTitleXnAddr(&address);
        if (status != XNET_GET_XNADDR_PENDING) {
            if (status == XNET_GET_XNADDR_NONE || address.ina.s_addr == 0) {
                LOGF("[net] the console has no address after %dms (status 0x%08x)",
                     waited, (unsigned)status);
                g_addressless = true;
            } else {
                const uint32_t ip = ntohl(address.ina.s_addr);
                LOGF("[net] address %u.%u.%u.%u after %dms",
                     (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
                     (ip >> 8) & 0xFF, ip & 0xFF, waited);
            }
            return;
        }
        bj::SleepMs(kAddressPollMs);
    }
    LOGF("[net] no address after %dms; the interface never came up", kAddressWaitMs);
    g_addressless = true;
}

}  // namespace

namespace Platform {

void Init()
{
    if (g_ready) return;
    g_ready = true;

    g_assetDir = kAssetRoot;

    g_dataDir = kDataRoot;
    MakeDirs(g_dataDir);
    MakeDirs(g_dataDir + "\\art");

    // Say so rather than failing quietly: everything that remembers anything
    // between launches goes through here.
    const std::string probe = NativePath(g_dataDir + "\\.writable");
    if (std::FILE* f = std::fopen(probe.c_str(), "wb")) {
        std::fclose(f);
        std::remove(probe.c_str());
    } else {
        LOGF("[boot] %s is not writable; nothing will be remembered",
             g_dataDir.c_str());
    }

    StartNetwork();
}

std::string DataDir()  { Init(); return g_dataDir; }
std::string AssetDir() { Init(); return g_assetDir; }

std::string CaBundlePath()
{
    // No certificate store on this console, so the bundle ships beside
    // the XEX.
    Init();
    return g_assetDir + "\\cacert.pem";
}

std::string NativePath(const std::string& path)
{
    std::string out = path;
    for (char& ch : out) if (ch == '/') ch = '\\';
    // "game:\\data\\art\\x.jpg" is right; a doubled separator, which
    // is what joining "cache:\\dir" and "/file" produces, is not.
    for (size_t i = 1; i < out.size(); ) {
        if (out[i] == '\\' && out[i - 1] == '\\') out.erase(i, 1);
        else ++i;
    }
    return out;
}

bool FileExists(const std::string& path)
{
    // GetFileAttributes is declared by the XDK, but INVALID_FILE_ATTRIBUTES is
    // a Win32 SDK macro the console headers do not carry. The value is part of
    // the function's contract, not of the SDK, so name it here.
    const DWORD kInvalidFileAttributes = 0xFFFFFFFFu;

    const DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != kInvalidFileAttributes;
}

bool MakeDirs(const std::string& path)
{
    if (path.empty()) return false;

    // Build the path a component at a time. Backslashes here, and the
    // "device:" prefix is not a directory that can be created.
    std::string partial;
    partial.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        partial += path[i];
        const bool sep  = (path[i] == '\\' || path[i] == '/');
        const bool last = (i + 1 == path.size());
        if (!sep && !last) continue;

        std::string dir = partial;
        if (sep) dir.pop_back();
        if (dir.empty() || dir.back() == ':') continue;
        CreateDirectoryA(dir.c_str(), nullptr);
    }
    return FileExists(path);
}

uint64_t NowMs()
{
    // Milliseconds since boot. Wraps after about seven weeks, which is
    // longer than a console stays awake between launches.
    return (uint64_t)GetTickCount();
}

const char* NetworkFault()
{
    Init();
    if (!g_network) return "The console could not start its network.";
    if (g_addressless) {
        return "The console has no network address. Check the network test "
               "in System Settings, then start this again.";
    }
    return "";
}

uint32_t LocalIPv4()
{
    // XNetGetTitleXnAddr answers PENDING while the interface comes up, so
    // this is asked rather than waited on. Discovery runs again later, and
    // falls back to the global broadcast address meanwhile.
    Init();
    if (!g_network) return 0;

    XNADDR address;
    std::memset(&address, 0, sizeof(address));
    const DWORD status = XNetGetTitleXnAddr(&address);
    if (status == XNET_GET_XNADDR_PENDING || status == XNET_GET_XNADDR_NONE) return 0;

    return ntohl(address.ina.s_addr);
}

// The console's wireless sustains about 3.5 Mbit/s, well under what a 720p
// transcode asks for, so cap the request to what the link can carry. Wired is
// left alone.
uint32_t LinkBitrateCeiling()
{
    Init();
    return g_wireless ? 3000000u : 0u;
}

void SetOrientation(Orientation) {}   // one screen, fixed

// Nothing outside the app to tell, and nowhere for it to keep playing.
void NowPlaying(const std::string&, const std::string&, const std::string&,
                double, const std::string&) {}
void PlaybackState(bool, double) {}
void PlaybackStopped() {}
Transport TakeTransport() { return Transport::None; }
double TakeSeekRequest() { return -1.0; }
void SetImmersive(bool) {}   // already the whole screen

// The mode the console is scaling to, which is what the picture lands in,
// rather than anything about the frame the game hands over.
bool DisplayIsWidescreen()
{
    XVIDEO_MODE mode;
    memset(&mode, 0, sizeof(mode));
    XGetVideoMode(&mode);
    return mode.fIsWideScreen != FALSE;
}

void LogVideoCapabilities()
{
    // Nothing to probe. The XDK's video decoder is XMV, meaning WMV9 and
    // VC-1 through xmedia2.lib, and there is no H.264 block behind it, so
    // there is no hardware to ask about.
}

}  // namespace Platform
