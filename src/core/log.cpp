// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/log.h"

#include "core/platform.h"
#include "core/thread.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

// stderr goes nowhere on either Xbox, or on Android.
#if defined(_XBOX)
  #include <xtl.h>
#elif defined(__ANDROID__)
  #include <android/log.h>
#endif

namespace {

std::string g_path;
bj::Mutex  g_mutex;
bool       g_verbose = false;

}  // namespace

namespace Log {

void Init()
{
    bj::ScopedLock lock(g_mutex);
    g_path = Platform::DataDir() + "/log.txt";

    // Truncate the previous run.
    FILE* fp = std::fopen(Platform::NativePath(g_path).c_str(), "w");
    if (fp) {
        std::fprintf(fp, "%s %s\n", kAppName, kAppVersion);
        std::fclose(fp);
    }
}

void Shutdown()
{
    bj::ScopedLock lock(g_mutex);
    g_path.clear();
}

void SetVerbose(bool on)
{
    if (g_verbose == on) return;
    g_verbose = on;
    Write("[log] verbose %s", on ? "on" : "off");
}

bool Verbose() { return g_verbose; }

std::string Redact(const std::string& url)
{
    static const char* kSecrets[] = { "ApiKey=", "api_key=", "Token=",
                                      "X-Emby-Token=",
                                      "secret=", "password=" };
    std::string out = url;
    for (const char* name : kSecrets) {
        size_t at = 0;
        while ((at = out.find(name, at)) != std::string::npos) {
            const size_t from = at + std::strlen(name);
            size_t to = from;
            while (to < out.size() && out[to] != '&' && out[to] != '"' &&
                   out[to] != ' ') {
                ++to;
            }
            out.replace(from, to - from, "...");
            at = from + 3;
        }
    }
    return out;
}

void Write(const char* fmt, ...)
{
    char buffer[512];

    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    bj::ScopedLock lock(g_mutex);
#if defined(__ANDROID__)
    __android_log_write(ANDROID_LOG_INFO, kAppShortName, buffer);
#elif defined(_XBOX)
    {
        char line[544];
        std::snprintf(line, sizeof(line), "%s\r\n", buffer);
        OutputDebugStringA(line);
    }
#else
    std::fprintf(stderr, "%s\n", buffer);
#endif
    if (g_path.empty()) return;

    // Reopened per line: the console's FTP server cannot read a file the
    // running app holds open.
    FILE* fp = std::fopen(Platform::NativePath(g_path).c_str(), "a");
    if (!fp) return;
    std::fprintf(fp, "%s\n", buffer);
    std::fclose(fp);
}

}  // namespace Log
