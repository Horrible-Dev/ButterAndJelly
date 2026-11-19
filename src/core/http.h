// SPDX-License-Identifier: GPL-2.0-or-later

// http.h: the HTTP surface the Jellyfin layer uses.
//
// Everything platform specific, bringing a console's network stack up and
// finding the CA bundle, lives behind Http::Init.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct HttpHeader {
    std::string name;
    std::string value;
};

using HttpHeaders = std::vector<HttpHeader>;

struct HttpResponse {
    long        status = 0;
    std::string body;
    std::string error;    // transport-level failure, empty on success

    // Where the request actually ended up, once redirects were followed.
    // Empty where the backend cannot say, which is both Xboxes.
    std::string effectiveUrl;

    // What the server said it would send, or -1 if it did not say.
    long long   contentLength = -1;

    // First byte of a 206, from Content-Range, or -1 when absent. A server
    // may answer from somewhere other than where it was asked.
    long long   rangeStart = -1;

    // The session cookie a server handed back, name and value only, ready to
    // send straight back as a Cookie header. Empty when there was none.
    std::string setCookie;

    // A body cut short still carries 200, so error matters as much as status.
    bool ok() const { return status >= 200 && status < 300 && error.empty(); }
};

// Streaming sink: return false to abort the transfer (used to stop playback
// downloads promptly instead of waiting for the server to finish).
using HttpSink = std::function<bool(const uint8_t* data, size_t len)>;

// Told how long the body will be as soon as the server says so, rather than
// when the transfer ends. A stream that runs for the length of a song only
// learns its own size at the finish, which is too late to be useful.
using HttpLengthFn = std::function<void(long long)>;

namespace Http {

// Brings up the platform network stack and shared curl state. Safe to call
// more than once. Returns false if the console could not get a connection.
bool Init();
void Shutdown();

// Aborts everything in flight and fails new calls. A console gives an app
// only a moment to release the foreground.
void RequestAbort();
bool AbortRequested();

// Wall-clock ceiling for a whole request. The Wii U's wifi is slow enough
// that the curl default is too aggressive for large library fetches.
void SetTimeoutSeconds(long seconds);

HttpResponse Get(const std::string& url, const HttpHeaders& headers = {});
HttpResponse Post(const std::string& url,
                  const std::string& body,
                  const HttpHeaders& headers = {});

HttpResponse Delete(const std::string& url, const HttpHeaders& headers = {});

// Downloads to a file. Writes to <path>.part then renames, so an interrupted
// transfer never leaves a truncated image in the art cache.
bool GetToFile(const std::string& url,
               const std::string& path,
               const HttpHeaders& headers = {});

// Asked regularly while a transfer is open, including while it is stalled
// with nothing arriving. Answering false cuts it short. The sink can only
// refuse bytes it has been handed, so a server that accepts the connection
// and then sends nothing is only escapable through this.
using HttpAliveFn = std::function<bool()>;

// Streams a response through the sink without buffering the whole body.
HttpResponse GetStreaming(const std::string& url,
                          const HttpSink& sink,
                          const HttpHeaders& headers = {},
                          const HttpLengthFn& onLength = nullptr,
                          const HttpAliveFn& keepGoing = nullptr);

// Percent-encodes a value for use in a query string.
std::string UrlEncode(const std::string& in);

}  // namespace Http
