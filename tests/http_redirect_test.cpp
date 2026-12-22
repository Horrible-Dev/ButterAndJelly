// SPDX-License-Identifier: GPL-2.0-or-later

// The libcurl backend's redirects (src/platform/http_curl.cpp), against two
// small servers on this machine's loopback: which headers go along to the
// next server, what the caller's body handler is given, and where a
// redirect is not followed at all. Built and run by tests/run.sh.

#include "core/http.h"
#include "core/log.h"
#include "core/platform.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

// What the backend wants of the rest of the program.
namespace Log {
void Write(const char*, ...) {}
bool Verbose() { return false; }
std::string Redact(const std::string& url) { return url; }
}
namespace Platform {
std::string CaBundlePath() { return ""; }
bool FileExists(const std::string&) { return false; }
std::string NativePath(const std::string& path) { return path; }
uint64_t NowMs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}

namespace {

int g_failed = 0;
#define CHECK(what) do { if (!(what)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #what); } } while (0)

// One server: answers by path, and keeps the last request it got for each.
struct Server {
    int         listener = -1;
    int         port = 0;
    int         otherPort = 0;
    std::mutex  lock;
    std::string landed;      // the whole request that reached /landed, lowercased head
    int         requests = 0;
    std::thread thread;

    void start()
    {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener, (sockaddr*)&address, sizeof(address)) != 0 || listen(listener, 16) != 0) {
            std::perror("listen");
            std::exit(2);
        }
        socklen_t length = sizeof(address);
        getsockname(listener, (sockaddr*)&address, &length);
        port = ntohs(address.sin_port);
        thread = std::thread([this] { serve(); });
    }

    void stop()
    {
        shutdown(listener, SHUT_RDWR);
        close(listener);
        thread.join();
    }

    void reply(int client, const char* status, const std::string& location, const std::string& body)
    {
        std::string out = std::string("HTTP/1.1 ") + status + "\r\n";
        if (!location.empty()) out += "Location: " + location + "\r\n";
        out += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        (void)!write(client, out.data(), out.size());
    }

    void serve()
    {
        for (;;) {
            const int client = accept(listener, nullptr, nullptr);
            if (client < 0) return;
            std::string request;
            char buffer[2048];
            size_t headEnd = std::string::npos;
            size_t wanted = 0;
            for (;;) {
                const ssize_t got = read(client, buffer, sizeof(buffer));
                if (got <= 0) break;
                request.append(buffer, (size_t)got);
                if (headEnd == std::string::npos) {
                    headEnd = request.find("\r\n\r\n");
                    if (headEnd != std::string::npos) {
                        std::string lower = request.substr(0, headEnd);
                        for (char& ch : lower) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
                        const size_t at = lower.find("content-length:");
                        if (at != std::string::npos) wanted = (size_t)std::atoi(lower.c_str() + at + 15);
                    }
                }
                if (headEnd != std::string::npos && request.size() >= headEnd + 4 + wanted) break;
            }
            if (headEnd == std::string::npos) { close(client); continue; }
            const std::string path = request.substr(request.find(' ') + 1,
                request.find(' ', request.find(' ') + 1) - request.find(' ') - 1);
            const std::string other = "http://127.0.0.1:" + std::to_string(otherPort);
            {
                std::lock_guard<std::mutex> held(lock);
                ++requests;
                if (path == "/landed") {
                    landed = request;
                    for (size_t i = 0; i < headEnd; ++i) {
                        char& ch = landed[i];
                        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
                    }
                }
            }
            if      (path == "/landed")     reply(client, "200 OK", "", "ok");
            else if (path == "/go-other")   reply(client, "302 Found", other + "/landed", "the redirect's own body");
            else if (path == "/go-same")    reply(client, "302 Found", "/landed", "the redirect's own body");
            else if (path == "/see-other")  reply(client, "303 See Other", "/landed", "");
            else if (path == "/moved-post") reply(client, "301 Moved Permanently", "/landed", "");
            else if (path == "/go-file")    reply(client, "302 Found", "file:///etc/hosts", "");
            else if (path == "/loop")       reply(client, "302 Found", "/loop", "");
            else                            reply(client, "404 Not Found", "", "no");
            close(client);
        }
    }

    std::string taken()
    {
        std::lock_guard<std::mutex> held(lock);
        std::string out = landed;
        landed.clear();
        return out;
    }
};

bool has(const std::string& request, const char* text) { return request.find(text) != std::string::npos; }

const HttpHeaders kHeaders = {
    { "Accept", "application/json" },
    { "Authorization", "MediaBrowser Token=\"secret-one\"" },
    { "X-Emby-Authorization", "MediaBrowser Token=\"secret-two\"" },
    { "X-Emby-Token", "secret-three" },
    { "X-MediaBrowser-Token", "secret-four" },
    { "Cookie", "session=secret-five" },
};

}  // namespace

int main()
{
    Server first, second;
    first.start();
    second.start();
    first.otherPort = second.port;
    second.otherPort = first.port;
    const std::string a = "http://127.0.0.1:" + std::to_string(first.port);
    CHECK(Http::Init());

    // A redirect to another server: the request arrives, with what says
    // what is wanted and nothing that says who is asking.
    {
        const HttpResponse answer = Http::Get(a + "/go-other", kHeaders);
        const std::string landed = second.taken();
        CHECK(answer.ok());
        CHECK(answer.body == "ok");
        CHECK(has(answer.effectiveUrl, std::to_string(second.port).c_str()));
        CHECK(has(landed, "get /landed"));
        CHECK(has(landed, "accept: application/json"));
        CHECK(!has(landed, "authorization"));
        CHECK(!has(landed, "x-emby-token"));
        CHECK(!has(landed, "x-mediabrowser-token"));
        CHECK(!has(landed, "cookie"));
        CHECK(!has(landed, "secret"));
        CHECK(first.taken().empty());
    }

    // A redirect on the same server keeps every header.
    {
        const HttpResponse answer = Http::Get(a + "/go-same", kHeaders);
        const std::string landed = first.taken();
        CHECK(answer.ok());
        CHECK(answer.body == "ok");
        CHECK(has(landed, "authorization: mediabrowser token=\"secret-one\""));
        CHECK(has(landed, "x-emby-authorization: mediabrowser token=\"secret-two\""));
        CHECK(has(landed, "x-emby-token: secret-three"));
        CHECK(has(landed, "x-mediabrowser-token: secret-four"));
        CHECK(has(landed, "cookie: session=secret-five"));
    }

    // 303 turns a POST into a GET; 301 keeps it a POST, body and all.
    {
        HttpResponse answer = Http::Post(a + "/see-other", "name=value", kHeaders);
        std::string landed = first.taken();
        CHECK(answer.ok());
        CHECK(has(landed, "get /landed"));
        CHECK(!has(landed, "name=value"));

        answer = Http::Post(a + "/moved-post", "name=value", kHeaders);
        landed = first.taken();
        CHECK(answer.ok());
        CHECK(has(landed, "post /landed"));
        CHECK(has(landed, "name=value"));
        CHECK(has(landed, "x-emby-token: secret-three"));
    }

    // Not http or https: not followed.
    {
        const HttpResponse answer = Http::Get(a + "/go-file", kHeaders);
        CHECK(!answer.ok());
        CHECK(!answer.error.empty());
        CHECK(answer.body.empty());
    }

    // A redirect that never ends does.
    {
        first.requests = 0;
        const HttpResponse answer = Http::Get(a + "/loop", kHeaders);
        CHECK(!answer.ok());
        CHECK(answer.error == "too many redirects");
        CHECK(first.requests == 6);
    }

    // The streaming and to-file calls: only the final body reaches the caller.
    {
        std::string seen;
        const HttpResponse answer = Http::GetStreaming(a + "/go-other",
            [&seen](const uint8_t* data, size_t length) { seen.append((const char*)data, length); return true; },
            kHeaders);
        const std::string landed = second.taken();
        CHECK(answer.ok());
        CHECK(seen == "ok");
        CHECK(!has(landed, "secret"));

        char name[] = "/tmp/bj-redirect-test-XXXXXX";
        const int fd = mkstemp(name);
        close(fd);
        CHECK(Http::GetToFile(a + "/go-other", name, kHeaders));
        std::stringstream content;
        content << std::ifstream(name).rdbuf();
        CHECK(content.str() == "ok");
        CHECK(!has(second.taken(), "secret"));
        std::remove(name);
    }

    Http::Shutdown();
    first.stop();
    second.stop();
    std::printf(g_failed ? "%d checks failed\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
