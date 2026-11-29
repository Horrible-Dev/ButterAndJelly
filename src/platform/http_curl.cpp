// SPDX-License-Identifier: GPL-2.0-or-later

// http_curl.cpp: libcurl implementation of core/http.h.
//
// The only divergence is Init(): the console brings its network stack up
// through nn::ac and has no system CA store, so curl is pointed at a bundle
// shipped inside the .wuhb.

#include "core/http.h"
#include "core/text.h"
#include "core/thread.h"
#include "core/log.h"
#include "core/platform.h"

#include <curl/curl.h>

#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>

#ifdef __WIIU__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <nn/ac.h>
#include <nn/result.h>
#include <sys/socket.h>
#endif

#ifdef _XBOX
#include "platform/tls_xdk.h"
#endif

namespace {

bool  g_initialized = false;
std::atomic<bool> g_abort{false};
long  g_timeoutSeconds = 30;
std::string g_caBundlePath;   // empty => rely on the system store
#ifdef _XBOX
// The console's mbedTLS has no file access, so certificates go over as
// bytes rather than as a path it cannot open.
std::string g_caBundle;
#endif

size_t WriteToString(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t WriteToFile(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    auto* fp = static_cast<FILE*>(userdata);
    return fwrite(ptr, size, nmemb, fp) * size;
}

// Text only, and trimmed: the data types carry the payload, which does not
// belong in a log people paste into a chat.
int TraceToLog(CURL* curl, curl_infotype type, char* text, size_t length,
               void* userdata)
{
    (void)curl;
    (void)userdata;
    if (type != CURLINFO_TEXT) return 0;

    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        --length;
    }
    if (length > 0) LOGV("[curl] %.*s", (int)length, text);
    return 0;
}

struct SinkCtx {
    const HttpSink* sink;
    bool aborted = false;
};

size_t WriteToSink(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    auto* ctx = static_cast<SinkCtx*>(userdata);
    const size_t total = size * nmemb;
    if (!(*ctx->sink)(reinterpret_cast<const uint8_t*>(ptr), total)) {
        ctx->aborted = true;
        return 0;   // signals curl to abort with CURLE_WRITE_ERROR
    }
    return total;
}

#ifdef __WIIU__
// The console's default socket buffers are small: segments arrived at 0.5 to
// 1.9 Mbit/s against a 2.5 Mbit/s stream while the server served ten times
// realtime. A larger receive buffer and window scaling fix it.
int ConfigureSocket(void*, curl_socket_t socket, curlsocktype)
{
    int receiveBuffer = 256 * 1024;
    setsockopt(socket, SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer));

    // Window scaling: without it the TCP window caps throughput well below
    // what the link can carry.
    int enable = 1;
    setsockopt(socket, SOL_SOCKET, SO_WINSCALE, &enable, sizeof(enable));

    // Segments are fetched as one long read, so waiting to coalesce small
    // writes only adds latency.
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable));

    return CURL_SOCKOPT_OK;
}
#endif

// Lets a transfer be cut short. Returning non-zero makes curl abort. Called
// even while nothing is arriving, which is the only way out of a server that
// accepts the connection and then goes quiet.
int AbortProgressCallback(void* userdata, curl_off_t, curl_off_t,
                          curl_off_t, curl_off_t)
{
    if (g_abort.load()) return 1;
    const Http::HttpAliveFn* alive = (const Http::HttpAliveFn*)userdata;
    if (alive && *alive && !(*alive)()) return 1;
    return 0;
}

// Applies the settings every request shares.
void ApplyCommonOptions(CURL* curl, const std::string& url)
{
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, AbortProgressCallback);

#ifdef __WIIU__
    curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, ConfigureSocket);
    // curl's default receive buffer is 16KB, which means a great many small
    // reads through a stack that is slow per call.
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 256L * 1024L);
#endif

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    // curl turns a redirected POST into a GET unless told otherwise, which
    // is how a server behind a plain-to-TLS redirect answers 400 to a sign
    // in: the body never arrives and the route is a GET one. 303 is left
    // alone, because becoming a GET is what a 303 means.
    curl_easy_setopt(curl, CURLOPT_POSTREDIR,
                     (long)(CURL_REDIR_POST_301 | CURL_REDIR_POST_302));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, g_timeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");   // gzip if built in
    curl_easy_setopt(curl, CURLOPT_USERAGENT, kAppUserAgent);

    if (Log::Verbose()) {
        curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION, TraceToLog);
        curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
    }

#ifdef _XBOX
    if (!g_caBundle.empty()) {
        curl_blob blob;
        blob.data  = (void*)g_caBundle.data();
        blob.len   = g_caBundle.size();
        blob.flags = CURL_BLOB_NOCOPY;   // outlives every transfer
        curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
    }
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, g_caBundle.empty() ? 0L : 1L);
#else
    if (!g_caBundlePath.empty()) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, g_caBundlePath.c_str());
    }
#endif
#ifdef __WIIU__
    // The console has no clock guarantee before the user sets it, and a
    // skewed clock makes every certificate look expired. Verifying the host
    // name still catches the case that matters on a LAN.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, g_caBundlePath.empty() ? 0L : 1L);
#endif
}

curl_slist* BuildHeaderList(const HttpHeaders& headers)
{
    curl_slist* list = nullptr;
    for (const HttpHeader& h : headers) {
        const std::string line = h.name + ": " + h.value;
        list = curl_slist_append(list, line.c_str());
    }
    return list;
}

// Accumulates the response headers so a session cookie can be picked out.
size_t CollectHeaders(char* data, size_t size, size_t nmemb, void* userp)
{
    const size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(data, total);
    return total;
}

// Watches the headers go past for the one that says how long the body is,
// and says so straight away. Waiting for the transfer to end is no use to
// something that will be reading for the length of a song.
struct LengthWatch {
    const HttpLengthFn* fn = nullptr;
    bool told = false;
};

size_t WatchForLength(char* data, size_t size, size_t nmemb, void* userp)
{
    const size_t total = size * nmemb;
    LengthWatch* watch = static_cast<LengthWatch*>(userp);
    if (watch->told || !watch->fn || !*watch->fn) return total;

    // "Content-Length: 4096", case insensitive as headers always are.
    static const char kName[] = "content-length:";
    if (total > sizeof(kName)) {
        std::string line(data, total);
        std::string lower = line;
        for (char& ch : lower) {
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        }
        if (lower.compare(0, sizeof(kName) - 1, kName) == 0) {
            const char* at = line.c_str() + sizeof(kName) - 1;
            while (*at == ' ' || *at == '\t') ++at;
            const long long length = bj::ParseDigits(at);
            if (length > 0) {
                watch->told = true;
                (*watch->fn)(length);
            }
        }
    }
    return total;
}

// "Set-Cookie: name=value; Path=/" reduces to what a Cookie header needs.
std::string FirstSetCookie(const std::string& headers)
{
    size_t pos = 0;
    while (pos < headers.size()) {
        size_t eol = headers.find('\n', pos);
        if (eol == std::string::npos) eol = headers.size();

        std::string line = headers.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();

        std::string lower = line.substr(0, 11);
        for (char& ch : lower) {
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        }
        if (lower != "set-cookie:") continue;

        std::string value = line.substr(11);
        while (!value.empty() && value.front() == ' ') value.erase(value.begin());
        const size_t semi = value.find(';');
        if (semi != std::string::npos) value = value.substr(0, semi);
        if (!value.empty()) return value;
    }
    return "";
}

HttpResponse Perform(CURL* curl, curl_slist* headerList)
{
    HttpResponse resp;

    // curl's own string for any TLS failure is "SSL connect error", which
    // says nothing about which of a dozen reasons it was. The backend writes
    // the real one here. It has to outlive the transfer, so it lives beside
    // it rather than with the rest of the options.
    char detail[CURL_ERROR_SIZE];
    detail[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, detail);

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        resp.error = (detail[0] != '\0') ? detail : curl_easy_strerror(rc);
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
    {
        char* landed = nullptr;
        if (curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &landed) == CURLE_OK &&
            landed) {
            resp.effectiveUrl = landed;
        }
    }
    // A slow request is logged whether or not the debug log is on, split
    // into where the time went, since "it took ages" has five causes.
    {
        curl_off_t dns = 0, tcp = 0, tls = 0, first = 0, total = 0;
        curl_easy_getinfo(curl, CURLINFO_NAMELOOKUP_TIME_T, &dns);
        curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME_T, &tcp);
        curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME_T, &tls);
        curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &first);
        curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME_T, &total);
        if (total >= 2000000) {
            LOGF("[http] slow: %s %ldms (dns %ld, connect %ld, tls %ld, "
                 "first byte %ld)%s%s",
                 Log::Redact(resp.effectiveUrl).c_str(),
                 (long)(total / 1000), (long)(dns / 1000), (long)(tcp / 1000),
                 (long)(tls / 1000), (long)(first / 1000),
                 resp.error.empty() ? "" : ", ", resp.error.c_str());
        }
    }
    if (headerList) curl_slist_free_all(headerList);
    curl_easy_cleanup(curl);
    return resp;
}

}  // namespace

namespace Http {

bool Init()
{
    // Not std::call_once: the consoles' libc++ has no __call_once to link
    // against.
    static bj::Mutex guard;
    static bool done = false;
    static bool result = false;

    bj::ScopedLock held(guard);
    if (done) return result;
    done = true;

    [&] {
#ifdef __WIIU__
        // Bring the console's network interface up before curl touches a
        // socket. These return NNResult, not an errno-style int.
        if (NNResult_IsFailure(ACInitialize())) {
            LOGF("[http] ACInitialize failed");
            return;
        }

        // Aroma usually has the link up already; only dial if it is not.
        // ACConnectWithConfigId blocks for seconds on a cold association.
        BOOL connected = FALSE;
        if (NNResult_IsFailure(ACIsApplicationConnected(&connected)) || !connected) {
            ACConfigId configId = 0;
            if (NNResult_IsFailure(ACGetStartupId(&configId))) {
                LOGF("[http] no network config on this console");
                return;
            }
            if (NNResult_IsFailure(ACConnectWithConfigId(configId))) {
                LOGF("[http] could not join the network");
                return;
            }
        }

        uint32_t ip = 0;
        if (NNResult_IsSuccess(ACGetAssignedAddress(&ip))) {
            LOGF("[http] console address %u.%u.%u.%u",
                 (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
                 (ip >> 8) & 0xFF, ip & 0xFF);
        }
#endif
#ifdef _XBOX
        // mbedTLS needs its locks before the first handshake, so before
        // curl is initialized at all.
        bj::XdkTlsInit();
#endif
        if (curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK) {
            LOGF("[http] curl_global_init failed");
            return;
        }

        const std::string bundle = Platform::CaBundlePath();
        if (!bundle.empty() && Platform::FileExists(bundle)) {
            g_caBundlePath = bundle;
        }
#ifdef _XBOX
        if (!g_caBundlePath.empty()) {
            const std::string native = Platform::NativePath(g_caBundlePath);
            if (FILE* fp = std::fopen(native.c_str(), "rb")) {
                char chunk[8192];
                size_t got;
                while ((got = std::fread(chunk, 1, sizeof(chunk), fp)) > 0) {
                    g_caBundle.append(chunk, got);
                }
                std::fclose(fp);
            }
            if (g_caBundle.empty()) {
                LOGF("[http] could not read %s; https will not verify",
                     native.c_str());
            } else {
                LOGF("[http] %u bytes of certificates loaded",
                     (unsigned)g_caBundle.size());
            }
        }
#endif

        const curl_version_info_data* built = curl_version_info(CURLVERSION_NOW);
        LOGF("[http] curl %s, %s", built->version,
             built->ssl_version ? built->ssl_version : "no TLS");
        if (!bundle.empty() && g_caBundlePath.empty()) {
            LOGF("[http] no certificates at %s, so https:// will not verify",
                 bundle.c_str());
        }

        g_initialized = true;
        result = true;
    }();

    return result;
}

void Shutdown()
{
    if (!g_initialized) return;
    curl_global_cleanup();
#ifdef __WIIU__
    ACFinalize();
#endif
    g_initialized = false;
}

void RequestAbort()
{
    g_abort = true;
}

bool AbortRequested()
{
    return g_abort.load();
}

void SetTimeoutSeconds(long seconds)
{
    if (seconds > 0) g_timeoutSeconds = seconds;
}

// Everything the three string-returning calls set up the same way.
struct StringRequest {
    CURL*        curl = nullptr;
    curl_slist*  list = nullptr;
    std::string  body;
    std::string  rawHeaders;

    bool begin(const std::string& url, const HttpHeaders& headers)
    {
        curl = curl_easy_init();
        if (!curl) return false;
        ApplyCommonOptions(curl, url);
        list = BuildHeaderList(headers);
        if (list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, CollectHeaders);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &rawHeaders);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        return true;
    }

    HttpResponse finish(const char* verb, const std::string& url)
    {
        const uint64_t started = Log::Verbose() ? Platform::NowMs() : 0;
        HttpResponse done = Perform(curl, list);
        done.body      = std::move(body);
        done.setCookie = FirstSetCookie(rawHeaders);
        LOGV("[http] %s %s -> %ld, %lu bytes, %lums%s%s", verb,
             Log::Redact(url).c_str(), done.status,
             (unsigned long)done.body.size(),
             (unsigned long)(Platform::NowMs() - started),
             done.error.empty() ? "" : ", ", done.error.c_str());
        return done;
    }
};

HttpResponse Get(const std::string& url, const HttpHeaders& headers)
{
    StringRequest request;
    if (!request.begin(url, headers)) {
        HttpResponse resp;
        resp.error = "curl_easy_init failed";
        return resp;
    }
    return request.finish("GET", url);
}

HttpResponse Post(const std::string& url,
                  const std::string& body,
                  const HttpHeaders& headers)
{
    StringRequest request;
    if (!request.begin(url, headers)) {
        HttpResponse resp;
        resp.error = "curl_easy_init failed";
        return resp;
    }
    curl_easy_setopt(request.curl, CURLOPT_POST, 1L);
    curl_easy_setopt(request.curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(request.curl, CURLOPT_POSTFIELDSIZE, (long)body.size());
    return request.finish("POST", url);
}

HttpResponse Delete(const std::string& url, const HttpHeaders& headers)
{
    StringRequest request;
    if (!request.begin(url, headers)) {
        HttpResponse resp;
        resp.error = "curl_easy_init failed";
        return resp;
    }
    curl_easy_setopt(request.curl, CURLOPT_CUSTOMREQUEST, "DELETE");
    return request.finish("DELETE", url);
}

bool GetToFile(const std::string& url,
               const std::string& path,
               const HttpHeaders& headers)
{
    // Renamed into place so an interrupted transfer leaves no truncated
    // image. Through NativePath: a console wanting backslashes just fails
    // to open the file.
    const std::string tmp  = Platform::NativePath(path + ".part");
    const std::string dest = Platform::NativePath(path);
    FILE* fp = std::fopen(tmp.c_str(), "wb");
    if (!fp) {
        LOGF("[http] cannot write %s", tmp.c_str());
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) { std::fclose(fp); std::remove(tmp.c_str()); return false; }

    ApplyCommonOptions(curl, url);
    curl_slist* list = BuildHeaderList(headers);
    if (list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);

    HttpResponse done = Perform(curl, list);
    std::fclose(fp);

    if (!done.ok()) {
        std::remove(tmp.c_str());
        return false;
    }
    // The XDK's rename will not replace an existing file.
    std::remove(dest.c_str());
    if (std::rename(tmp.c_str(), dest.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

HttpResponse GetStreaming(const std::string& url,
                          const HttpSink& sink,
                          const HttpHeaders& headers,
                          const HttpLengthFn& onLength,
                          const HttpAliveFn& keepGoing)
{
    HttpResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) { resp.error = "curl_easy_init failed"; return resp; }

    if (keepGoing) curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &keepGoing);

    LengthWatch watch{ &onLength, false };
    if (onLength) {
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, WatchForLength);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &watch);
    }

    SinkCtx ctx{ &sink, false };
    ApplyCommonOptions(curl, url);

    // A total timeout would cut every track off at the same moment, since
    // the sink holds the stream back on purpose. This watches for a
    // connection that has stopped moving instead.
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, g_timeoutSeconds);

    curl_slist* list = BuildHeaderList(headers);
    if (list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToSink);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);

    HttpResponse done = Perform(curl, list);
    // A caller-requested stop is not a failure; report it as such.
    if (ctx.aborted) done.error.clear();
    return done;
}

std::string UrlEncode(const std::string& in)
{
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size() * 3);
    for (unsigned char c : in) {
        const bool unreserved = (c >= 'A' && c <= 'Z') ||
                                (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out += (char)c;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

}  // namespace Http
