// SPDX-License-Identifier: GPL-2.0-or-later

// platform_desktop.cpp: macOS/Linux/Windows and Android host services.

#include "core/platform.h"

#include "core/log.h"
#include "core/thread.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <unistd.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

#if defined(__APPLE__)
  #include <mach-o/dyld.h>
#endif

#if defined(__ANDROID__)
  // The app's own directory, which only SDL knows how to ask for, and the
  // JNI needed to walk the assets inside the APK.
  #include <SDL.h>
  #include <jni.h>
#endif

namespace {

std::string g_dataDir;
std::string g_assetDir;

std::string HomeDir()
{
    if (const char* h = std::getenv("HOME")) return h;
#ifdef _WIN32
    if (const char* p = std::getenv("USERPROFILE")) return p;
#endif
    return ".";
}

#if defined(__ANDROID__)

// AssetManager.list returns nothing for a file and its contents for a
// directory, which is the only way to tell the two apart from here.
void WalkAssets(JNIEnv* env, jobject assets, jmethodID list,
                const std::string& path, std::vector<std::string>& out)
{
    jstring jpath = env->NewStringUTF(path.c_str());
    jobjectArray names = (jobjectArray)env->CallObjectMethod(assets, list, jpath);
    env->DeleteLocalRef(jpath);
    if (!names) return;

    const jsize count = env->GetArrayLength(names);
    if (count == 0) {
        out.push_back(path);
        env->DeleteLocalRef(names);
        return;
    }
    for (jsize i = 0; i < count; ++i) {
        jstring item = (jstring)env->GetObjectArrayElement(names, i);
        if (const char* chars = env->GetStringUTFChars(item, nullptr)) {
            WalkAssets(env, assets, list, path + "/" + chars, out);
            env->ReleaseStringUTFChars(item, chars);
        }
        env->DeleteLocalRef(item);
    }
    env->DeleteLocalRef(names);
}

#endif

}  // namespace

namespace Platform {

#if defined(__ANDROID__)

// stdio cannot see inside an APK, so the asset tree is copied out once. The
// stamp is the install time, not the version: reinstalling the same version
// is the normal case while developing.
static void UnpackAssets(const std::string& into)
{
    JNIEnv* env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    jobject activity = (jobject)SDL_AndroidGetActivity();
    if (!env || !activity) {
        LOGF("[boot] no JNI environment; assets cannot be unpacked");
        return;
    }

    jclass activityClass = env->GetObjectClass(activity);

    char want[80] = { 0 };
    {
        jlong installed = 0;
        if (jmethodID stampOf = env->GetMethodID(activityClass, "buildStamp",
                                                 "()J")) {
            installed = env->CallLongMethod(activity, stampOf);
        }
        std::snprintf(want, sizeof(want), "%s %lld", kAppVersion,
                      (long long)installed);
    }

    const std::string stamp = into + "/.version";
    if (FILE* fp = std::fopen(stamp.c_str(), "rb")) {
        char have[80] = { 0 };
        const size_t got = std::fread(have, 1, sizeof(have) - 1, fp);
        std::fclose(fp);
        if (got > 0 && std::string(have) == want) {
            env->DeleteLocalRef(activityClass);
            // A local reference, whatever the name suggests.
            env->DeleteLocalRef(activity);
            return;
        }
    }

    jmethodID getAssets = env->GetMethodID(activityClass, "getAssets",
                                           "()Landroid/content/res/AssetManager;");
    jobject assets = env->CallObjectMethod(activity, getAssets);
    jclass assetClass = env->GetObjectClass(assets);
    jmethodID list = env->GetMethodID(assetClass, "list",
                                      "(Ljava/lang/String;)[Ljava/lang/String;");

    std::vector<std::string> files;
    WalkAssets(env, assets, list, "assets", files);

    size_t written = 0;
    for (const std::string& name : files) {
        const std::string dest = g_dataDir + "/" + name;
        const size_t slash = dest.rfind('/');
        if (slash != std::string::npos) MakeDirs(dest.substr(0, slash));

        // SDL looks in internal storage before the APK, so leaving the old
        // copy means opening the file as its own source and truncating it.
        std::remove(dest.c_str());

        SDL_RWops* in = SDL_RWFromFile(name.c_str(), "rb");
        if (!in) continue;
        FILE* out = std::fopen(dest.c_str(), "wb");
        if (!out) { SDL_RWclose(in); continue; }

        char chunk[16384];
        for (;;) {
            const size_t got = SDL_RWread(in, chunk, 1, sizeof(chunk));
            if (got == 0) break;
            std::fwrite(chunk, 1, got, out);
        }
        std::fclose(out);
        SDL_RWclose(in);
        ++written;
    }

    if (FILE* fp = std::fopen(stamp.c_str(), "wb")) {
        std::fwrite(want, 1, std::strlen(want), fp);
        std::fclose(fp);
    }
    LOGF("[boot] unpacked %lu of %lu asset(s)", (unsigned long)written,
         (unsigned long)files.size());

    env->DeleteLocalRef(assets);
    env->DeleteLocalRef(assetClass);
    env->DeleteLocalRef(activityClass);
    // A local reference, whatever the name suggests.
    env->DeleteLocalRef(activity);
}

#endif

void Init()
{
    if (!g_dataDir.empty()) return;

#if defined(__ANDROID__)
    // Private to the app and wiped when it is uninstalled, which is where
    // Android expects settings and caches to live.
    if (const char* internal = SDL_AndroidGetInternalStoragePath()) {
        g_dataDir = internal;
    } else {
        g_dataDir = "/data/local/tmp/" + std::string(kAppShortName);
    }
#elif defined(__APPLE__)
    g_dataDir = HomeDir() + "/Library/Application Support/" + kAppShortName;
#elif defined(_WIN32)
    const char* appData = std::getenv("APPDATA");
    g_dataDir = (appData ? std::string(appData) : HomeDir()) + "\\" + kAppShortName;
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    g_dataDir = xdg ? std::string(xdg) + "/" + kAppShortName
                    : HomeDir() + "/.local/share/" + kAppShortName;
#endif
    MakeDirs(g_dataDir);
    MakeDirs(g_dataDir + "/art");

#if defined(__ANDROID__)
    g_assetDir = g_dataDir + "/assets";
    UnpackAssets(g_assetDir);
    return;
#endif

    // Assets live next to the source tree during development; an installed
    // build can override this without touching the portable code.
    if (const char* override = std::getenv("BUTTERANDJELLY_ASSETS")) {
        g_assetDir = override;
        return;
    }
#if defined(__APPLE__)
    // A bundle's working directory is not the source tree.
    {
        char path[4096];
        uint32_t size = sizeof(path);
        if (_NSGetExecutablePath(path, &size) == 0) {
            std::string exe(path);
            const size_t slash = exe.rfind('/');
            if (slash != std::string::npos) {
                const std::string dir = exe.substr(0, slash);
                const std::string bundled = dir + "/../Resources/assets";
                struct stat info;
                if (stat(bundled.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
                    g_assetDir = bundled;
                    return;
                }
            }
        }
    }
#endif
    g_assetDir = "assets";
}

std::string DataDir()  { Init(); return g_dataDir; }
std::string AssetDir() { Init(); return g_assetDir; }

std::string CaBundlePath()
{
#if defined(__ANDROID__)
    // mbedTLS carries no trust store of its own, so HTTPS depends entirely on
    // the bundle we ship.
    Init();
    return g_assetDir + "/cacert.pem";
#else
    // Desktop platforms have a system trust store curl already knows about.
    return "";
#endif
}

// Both of these spell paths the way the code above already does.
std::string NativePath(const std::string& path) { return path; }

bool FileExists(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && st.st_size >= 0;
}

bool MakeDirs(const std::string& path)
{
    if (path.empty()) return false;
    std::string partial;
    partial.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        partial += path[i];
        const bool sep  = (path[i] == '/' || path[i] == '\\');
        const bool last = (i + 1 == path.size());
        if ((sep || last) && partial.size() > 1) {
            std::string dir = partial;
            if (sep) dir.pop_back();
            if (!dir.empty()) MKDIR(dir.c_str());
        }
    }
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

const char* NetworkFault() { return ""; }

uint32_t LocalIPv4()
{
#ifdef _WIN32
    return 0;   // the desktop path only needs this on POSIX
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return 0;

    uint32_t found = 0;
    for (ifaddrs* it = list; it; it = it->ifa_next) {
        if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
        if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
        const auto* addr = reinterpret_cast<const sockaddr_in*>(it->ifa_addr);
        found = ntohl(addr->sin_addr.s_addr);
        break;
    }
    freeifaddrs(list);
    return found;
#endif
}

// Wired, or a wireless link fast enough not to matter.
uint32_t LinkBitrateCeiling()
{
    return 0;
}

#if defined(__ANDROID__)
namespace {

// Filled from whichever thread the button arrived on, read by the frame
// loop. One deep: a person cannot press two things at once, and if they
// somehow do, the newer one is what they meant.
bj::Mutex g_transportMutex;
Transport g_transport   = Transport::None;
double    g_seekRequest = -1.0;


// The activity, and one of its methods. Looked up per call rather than
// cached: the activity is recreated on a fold or a task switch, and a stale
// reference to the old one is worse than a lookup.
bool WithActivity(JNIEnv** env, jobject* activity, jclass* cls,
                  const char* method, const char* signature, jmethodID* id)
{
    *env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    if (!*env) return false;
    *activity = (jobject)SDL_AndroidGetActivity();
    if (!*activity) return false;
    *cls = (*env)->GetObjectClass(*activity);
    *id  = (*env)->GetMethodID(*cls, method, signature);
    if (*id) return true;
    (*env)->DeleteLocalRef(*cls);
    (*env)->DeleteLocalRef(*activity);
    return false;
}

void Release(JNIEnv* env, jobject activity, jclass cls)
{
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_dev_horrible_butterandjelly_MainActivity_nativeTransport(JNIEnv*, jclass,
                                                              jint command)
{
    bj::ScopedLock lock(g_transportMutex);
    g_transport = (Transport)command;
}

extern "C" JNIEXPORT void JNICALL
Java_dev_horrible_butterandjelly_MainActivity_nativeSeek(JNIEnv*, jclass,
                                                         jlong positionMs)
{
    bj::ScopedLock lock(g_transportMutex);
    g_seekRequest = (double)positionMs / 1000.0;
}

#endif

void NowPlaying(const std::string& title, const std::string& artist,
                const std::string& album, double durationSeconds,
                const std::string& coverPath)
{
#if defined(__ANDROID__)
    JNIEnv* env; jobject activity; jclass cls; jmethodID method;
    if (!WithActivity(&env, &activity, &cls, "nowPlaying",
                      "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
                      "JLjava/lang/String;)V", &method)) {
        return;
    }
    jstring jTitle  = env->NewStringUTF(title.c_str());
    jstring jArtist = env->NewStringUTF(artist.c_str());
    jstring jAlbum  = env->NewStringUTF(album.c_str());
    jstring jCover  = env->NewStringUTF(coverPath.c_str());
    env->CallVoidMethod(activity, method, jTitle, jArtist, jAlbum,
                        (jlong)(durationSeconds * 1000.0), jCover);
    env->DeleteLocalRef(jTitle);
    env->DeleteLocalRef(jArtist);
    env->DeleteLocalRef(jAlbum);
    env->DeleteLocalRef(jCover);
    Release(env, activity, cls);
#else
    (void)title; (void)artist; (void)album; (void)durationSeconds;
    (void)coverPath;
#endif
}

void PlaybackState(bool playing, double positionSeconds)
{
#if defined(__ANDROID__)
    JNIEnv* env; jobject activity; jclass cls; jmethodID method;
    if (!WithActivity(&env, &activity, &cls, "playbackState", "(ZJ)V", &method)) {
        return;
    }
    env->CallVoidMethod(activity, method, (jboolean)playing,
                        (jlong)(positionSeconds * 1000.0));
    Release(env, activity, cls);
#else
    (void)playing; (void)positionSeconds;
#endif
}

void SetImmersive(bool immersive)
{
#if defined(__ANDROID__)
    // Only on a change: each one is a window attribute update and a layout.
    static int current = -1;
    if ((int)immersive == current) return;

    JNIEnv* env; jobject activity; jclass cls; jmethodID method;
    if (!WithActivity(&env, &activity, &cls, "setImmersive", "(Z)V", &method)) {
        return;
    }
    current = (int)immersive;
    env->CallVoidMethod(activity, method, (jboolean)immersive);
    Release(env, activity, cls);
#else
    (void)immersive;
#endif
}

void PlaybackStopped()
{
#if defined(__ANDROID__)
    JNIEnv* env; jobject activity; jclass cls; jmethodID method;
    if (!WithActivity(&env, &activity, &cls, "playbackStopped", "()V", &method)) {
        return;
    }
    env->CallVoidMethod(activity, method);
    Release(env, activity, cls);
#endif
}

Transport TakeTransport()
{
#if defined(__ANDROID__)
    bj::ScopedLock lock(g_transportMutex);
    const Transport taken = g_transport;
    g_transport = Transport::None;
    return taken;
#else
    return Transport::None;
#endif
}

double TakeSeekRequest()
{
#if defined(__ANDROID__)
    bj::ScopedLock lock(g_transportMutex);
    const double taken = g_seekRequest;
    g_seekRequest = -1.0;
    return taken;
#else
    return -1.0;
#endif
}

void SetOrientation(Orientation orientation)
{
#if defined(__ANDROID__)
    // Only a change is sent: repeating costs a JNI round trip and a layout
    // pass. Starts at "not known" rather than a guess, since the task
    // restores the last orientation asked for and a guess would skip the
    // call that corrects it.
    static int current = -1;
    const int wanted = (orientation == Orientation::Portrait) ? 1
                     : (orientation == Orientation::Free)     ? 2 : 0;
    if (wanted == current) return;

    JNIEnv* env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    jobject activity = (jobject)SDL_AndroidGetActivity();
    if (!env || !activity) return;
    current = wanted;

    jclass activityClass = env->GetObjectClass(activity);
    // The activity's own method rather than setRequestedOrientation, which
    // must be called on the UI thread. This is the SDL thread.
    jmethodID setter = env->GetMethodID(activityClass, "setOrientationMode",
                                        "(I)V");
    if (setter) env->CallVoidMethod(activity, setter, (jint)wanted);
    env->DeleteLocalRef(activityClass);
    env->DeleteLocalRef(activity);
#else
    (void)orientation;
#endif
}

void LogVideoCapabilities()
{
    // Nothing to probe: the desktop build decodes in software.
}

uint64_t NowMs()
{
    using namespace std::chrono;
    return (uint64_t)duration_cast<milliseconds>(
        steady_clock::now().time_since_epoch()).count();
}

}  // namespace Platform
