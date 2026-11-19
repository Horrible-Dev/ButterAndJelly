// SPDX-License-Identifier: GPL-2.0-or-later
#include "core/player.h"

#include "core/features.h"

#include "core/hls.h"
#include "core/http.h"
#include "core/log.h"
#include "core/platform.h"
#include "core/ts_demux.h"
#include "core/video_decoder.h"
#include "core/thread.h"
#include "core/text.h"

#include <algorithm>
#include <cstdint>

namespace {

// Sized by memory, not by a frame count: forty 720p frames plus the retired
// pool would be 100MB on top of the decoder's own.
constexpr size_t kFrameQueueBytes = (size_t)BJ_FRAME_QUEUE_MB * 1024 * 1024;
constexpr size_t kMinQueuedFrames = 12;
constexpr size_t kMaxQueuedFrames = 40;

// More than the stream's reordering depth.
constexpr size_t kMinFramesBeforeStart = 8;

// Whole segments held between the downloader and the decoder. Jellyfin's run
// three seconds each, and the server's transcode rate swings widely, so this
// is a minute of cover at about 12MB.
constexpr size_t kMaxBufferedSegments = 20;


constexpr int64_t kTimescale = 90000;   // MPEG-TS PTS units per second

}  // namespace

Player::Player() = default;

Player::~Player()
{
    close();
}

void Player::resetForOpen(double startSeconds)
{
    stopping_    = false;
    paused_      = false;
    audioOnly_   = false;
    videoWanted_ = true;
    decoded_  = 0;
    dropped_  = 0;
    basePts_  = -1;
    duration_ = 0.0;
    queueLimit_ = 0;
    framesBeforeStart_ = kMinFramesBeforeStart;
    startOffsetSeconds_ = startSeconds > 0.0 ? startSeconds : 0.0;
    clockStartMs_  = 0;
    pausedAtMs_    = -1;
    pausedTotalMs_ = 0;
    {
        bj::ScopedLock lock(mutex_);
        frames_.clear();
        pool_.clear();
        error_.clear();
        playSessionId_.clear();
    }

    {
        bj::ScopedLock lock(segmentMutex_);
        segments_.clear();
        downloadComplete_ = false;
    }

    state_ = State::Opening;
}

// The player only needs somewhere to fetch segments from.
bool Player::openAudio(JellyfinClient& client, const std::string& itemId,
                       double durationSeconds, std::string& error)
{
    close();

    const std::string url = client.audioStreamUrl(itemId);
    if (url.empty()) { error = "Could not build a stream URL"; return false; }

    client_ = &client;
    resetForOpen(0.0);
    audioOnly_ = true;
    {
        bj::ScopedLock lock(audioMutex_);
        audioDuration_   = durationSeconds;
        audioBase_       = 0.0;
        audioSeekTo_     = -1.0;
        audioTotalBytes_ = 0;
    }

    downloader_ = bj::Thread([this, url] { audioThread(url); }, "bj-music");
    return true;
}

// Asks the fetch to start again somewhere else. Where the whole length is
// known this is a byte offset into a file the server is already handing over
// untouched, so it costs a seek on a disk rather than an encoder.
void Player::seekAudio(double seconds)
{
    if (!audioOnly_.load()) return;
    bj::ScopedLock lock(audioMutex_);
    if (audioDuration_ <= 0.0 || audioTotalBytes_ <= 0) return;

    if (seconds < 0.0) seconds = 0.0;
    if (seconds > audioDuration_ - 1.0) seconds = audioDuration_ - 1.0;
    audioSeekTo_ = seconds;
}

bool Player::seekPending() const
{
    bj::ScopedLock lock(audioMutex_);
    return audioSeekTo_ >= 0.0;
}

bool Player::audioSeekable() const
{
    bj::ScopedLock lock(audioMutex_);
    return audioTotalBytes_ > 0;
}

// One HTTP GET, decoded as it arrives. No demuxer: the decoders behind
// Mp3Decoder find their own frame boundaries in whatever the network hands
// over. Seeking starts a new fetch from a byte offset.
void Player::audioThread(std::string url)
{
    long long from = 0;
    for (;;) {
        if (stopping_) return;
        if (!audioFetch(url, from)) return;

        bj::ScopedLock lock(audioMutex_);
        if (audioSeekTo_ < 0.0) break;

        // Where in the file that moment lives. Constant bitrate makes this
        // exact and variable bitrate makes it close, which is what every
        // player that seeks a plain file does.
        from = (long long)(audioTotalBytes_ * (audioSeekTo_ / audioDuration_));
        if (from < 0) from = 0;
        if (from >= audioTotalBytes_) {
            from = audioTotalBytes_ > 1 ? audioTotalBytes_ - 1 : 0;
        }
        audioBase_   = audioSeekTo_;
        audioSeekTo_ = -1.0;
    }

    // Let what is already queued finish before saying so.
    for (;;) {
        if (stopping_) return;
        double left = 0.0;
        {
            bj::ScopedLock lock(audioMutex_);
            left = audio_.isOpen() ? audio_.bufferedSeconds() : 0.0;
        }
        if (left <= 0.05) break;
        bj::SleepMs(100);
    }
    state_ = State::Ended;
}

bool Player::audioFetch(const std::string& url, long long from)
{
    std::string error;
    // Always MP3: the request names one container and one codec, so what
    // comes back is either the file as it stands or a conversion to it.
    // Whatever this build would otherwise prefer does not come into it.
    if (!audioDecoder_.open(kStreamTypeMpeg1Audio, error)) {
        setFailed(error.empty() ? "No audio decoder" : error);
        return false;
    }

    {
        bj::ScopedLock lock(audioMutex_);
        if (audio_.isOpen()) audio_.flush();
    }

    auto onPcm = [&](const uint8_t* pcm, size_t bytes) {
        bj::ScopedLock lock(audioMutex_);
        if (!audio_.isOpen()) {
            if (!audioDecoder_.formatKnown()) return;
            std::string openError;
            if (!audio_.open(audioDecoder_.sampleRate(),
                             audioDecoder_.channels(), openError)) {
                LOGF("[music] %s", openError.c_str());
                return;
            }
            LOGF("[music] %d Hz, %d channel(s)", audioDecoder_.sampleRate(),
                 audioDecoder_.channels());
            // The device opens paused so video can pre-roll against it.
            // There is no video here and nothing to wait for.
            audio_.setPaused(false);
            state_ = State::Playing;
        }
        audio_.queue(pcm, bytes);
    };

    // Enough of a head start that a stall on the network is not a gap in the
    // sound, and little enough that pressing play feels immediate.
    constexpr double kBufferSeconds = 6.0;

    HttpHeaders headers;
    if (from > 0) {
        headers.push_back({ "Range", "bytes=" + bj::ToString((long long)from) + "-" });
    }

    bool logged = false;   // the first four bytes, once, to name the container
    bool moved  = false;
    HttpResponse response = Http::GetStreaming(url, [&](const uint8_t* data,
                                                        size_t length) {
        if (stopping_) return false;
        if (seekPending()) { moved = true; return false; }
        if (!logged && length >= 4) {
            logged = true;
            LOGV("[music] stream opens %02X %02X %02X %02X", data[0], data[1],
                 data[2], data[3]);
        }

        audioDecoder_.decode(data, length, onPcm);

        // Reading faster than playing is what fills the buffer; past a few
        // seconds ahead, wait rather than hold the whole track in memory.
        for (;;) {
            if (stopping_) return false;
            if (seekPending()) { moved = true; return false; }
            double ahead = 0.0;
            {
                bj::ScopedLock lock(audioMutex_);
                ahead = audio_.isOpen() ? audio_.bufferedSeconds() : 0.0;
            }
            if (ahead < kBufferSeconds) break;
            bj::SleepMs(100);
        }
        return true;
    }, headers, [this, from](long long length) {
        // Only the first pass sees the whole length; a range answers with
        // what is left of it, which is not what a position maps onto.
        if (from != 0 || length <= 0) return;
        bj::ScopedLock lock(audioMutex_);
        audioTotalBytes_ = length;
    });

    if (stopping_) return false;
    if (moved) return true;

    if (!response.ok() && response.status != 0) {
        setFailed("The server would not send this track");
        return false;
    }
    {
        bj::ScopedLock lock(audioMutex_);
        if (!audio_.isOpen()) {
            setFailed("Nothing in this track would decode");
            return false;
        }
    }
    return true;
}

bool Player::openUrl(const std::string& masterUrl, double startSeconds,
                     std::string& error)
{
    close();
    if (masterUrl.empty()) { error = "No stream URL"; return false; }

    client_ = nullptr;
    resetForOpen(startSeconds);

    const std::string url = masterUrl;
    downloader_ = bj::Thread([this, url, startSeconds] {
        downloadUrlThread(url, startSeconds);
    }, "bj-download");
    decoder_ = bj::Thread([this] { decodeThread(); }, "bj-decode");
    return true;
}

bool Player::open(JellyfinClient& client, const std::string& itemId,
                  int maxHeight, double startSeconds, std::string& error)
{
    return open(client, itemId, maxHeight, startSeconds,
                JellyfinClient::PlaybackRequest(), error);
}

JellyfinClient::PlaybackPlan Player::plan() const
{
    bj::ScopedLock lock(mutex_);
    return plan_;
}

bool Player::open(JellyfinClient& client, const std::string& itemId,
                  int maxHeight, double startSeconds,
                  const JellyfinClient::PlaybackRequest& request,
                  std::string& error)
{
    close();

    if (!client.signedIn()) { error = "Not signed in"; return false; }

    client_ = &client;
    resetForOpen(startSeconds);

    // Copied, not captured: open() returns before the threads read these.
    // `client` outlives the player, so its address is safe to hold.
    JellyfinClient* clientPtr = &client;
    const std::string id = itemId;
    downloader_ = bj::Thread([this, clientPtr, id, maxHeight, startSeconds, request] {
        downloadThread(clientPtr, id, maxHeight, startSeconds, request);
    }, "bj-download");
    decoder_ = bj::Thread([this] { decodeThread(); }, "bj-decode");
    return true;
}

void Player::close()
{
    stopping_ = true;
    spaceCv_.notifyAll();
    segmentReadyCv_.notifyAll();
    segmentSpaceCv_.notifyAll();

    if (downloader_.joinable()) downloader_.join();
    if (decoder_.joinable())    decoder_.join();

    {
        bj::ScopedLock lock(segmentMutex_);
        segments_.clear();
        downloadComplete_ = false;
    }

    {
        bj::ScopedLock lock(audioMutex_);
        audio_.close();
        audioDecoder_.close();
    }
    {
        bj::ScopedLock lock(audioMutex_);
        audioStartPts_ = -1;
    }
    audioClockReady_.store(false);

    std::string session;
    {
        bj::ScopedLock lock(mutex_);
        frames_.clear();
        pool_.clear();
        session = playSessionId_;
        playSessionId_.clear();
    }

    // Leave no ffmpeg running on the server once we stop pulling segments.
    if (client_ && !session.empty()) client_->stopTranscode(session);

    client_ = nullptr;
    state_  = State::Idle;
}

void Player::setFailed(const std::string& message)
{
    LOGF("[player] failed: %s", message.c_str());
    {
        bj::ScopedLock lock(mutex_);
        error_ = message;
    }
    state_ = State::Failed;
}

std::string Player::errorText() const
{
    bj::ScopedLock lock(mutex_);
    return error_;
}

void Player::downloadThread(JellyfinClient* client, std::string itemId,
                            int maxHeight, double startSeconds,
                            JellyfinClient::PlaybackRequest request)
{
    std::string error;

    JellyfinClient::PlaybackPlan plan;
    if (!client->playbackInfo(itemId, request, plan, error)) { setFailed(error); return; }

    // Resolved here, between the server's description of the file and the
    // URL built from it, so a remembered language costs no second start.
    if (request.audioIndex < 0 && !request.audioLanguage.empty()) {
        if (const JfMediaSource* source = plan.source()) {
            const JfStream* best = nullptr;
            for (const JfStream* stream : source->ofType("Audio")) {
                if (stream->language != request.audioLanguage) continue;
                if (!best || (stream->isDefault && !best->isDefault)) best = stream;
            }
            if (best && best->index != plan.audioIndex) {
                LOGF("[player] audio %s, as chosen for this series",
                     request.audioLanguage.c_str());
                plan.audioIndex = best->index;
            }
        }
    }

    {
        bj::ScopedLock lock(mutex_);
        playSessionId_ = plan.playSessionId;
        plan_          = plan;
    }
    displayAspect_ = plan.displayAspect;
    LOGF("[player] source %dx%d %s %s level %d, display aspect %s",
         plan.width, plan.height, plan.videoCodec.c_str(),
         plan.videoProfile.c_str(), plan.videoLevel,
         bj::ToString(plan.displayAspect, 3).c_str());
    // Whether the server would have handed the file over untouched is the
    // first thing to know when someone asks why their machine is transcoding.
    const std::string ceiling = maxHeight > 0 ? bj::ToString(maxHeight) + "p"
                                              : "the source";
    LOGF("[player] %s, asking for %s",
         plan.directPlay ? "server says direct play" : "server will transcode",
         ceiling.c_str());

    const std::string masterUrl = client->videoHlsUrl(plan, maxHeight);
    streamFrom(masterUrl, startSeconds);
}

// Everything after "here is a playlist": fetch it, walk the segments, feed
// the demuxer. Shared, because which service produced the playlist makes no
// difference from this point on.
void Player::downloadUrlThread(std::string masterUrl, double startSeconds)
{
    streamFrom(masterUrl, startSeconds);
}

void Player::streamFrom(const std::string& masterUrl, double startSeconds)
{
    std::string error;
    if (masterUrl.empty()) { setFailed("Could not build a stream URL"); return; }

    // The server starts the transcode to build this playlist, so the first
    // attempt can outlast the request deadline.
    HlsPlaylist playlist;
    bool loaded = false;
    for (int attempt = 0; attempt < 4 && !stopping_; ++attempt) {
        if (playlist.load(masterUrl, error)) { loaded = true; break; }
        LOGF("[hls] playlist attempt %d failed (%s), retrying",
             attempt + 1, error.c_str());
        bj::SleepMs(1000 * (attempt + 1));
    }
    if (stopping_) return;
    if (!loaded) { setFailed(error); return; }
    duration_ = playlist.totalDuration();
    LOGV("[hls] %lu segments over %ss",
         (unsigned long)playlist.segments().size(),
         bj::ToString(duration_, 0).c_str());

    // Seek by choosing a segment rather than with startTimeTicks: the server
    // still numbers the playlist from zero, so the offset does not move it.
    const std::vector<HlsSegment>& segments = playlist.segments();
    size_t firstSegment = 0;
    if (startSeconds > 0.0) {
        firstSegment = playlist.segmentAt(startSeconds);
        startOffsetSeconds_ = segments[firstSegment].startTime;
        LOGF("[player] starting at segment %lu of %lu, %ss in",
             (unsigned long)firstSegment, (unsigned long)segments.size(),
             bj::ToString(startOffsetSeconds_, 0).c_str());
    }

    for (size_t index = firstSegment; index < segments.size(); ++index) {
        const HlsSegment& segment = segments[index];
        if (stopping_) break;

        // Wait for room before fetching, so memory stays bounded.
        {
            bj::Lock lock(segmentMutex_);
            segmentSpaceCv_.wait(lock, [this] {
                return stopping_.load() || segments_.size() < kMaxBufferedSegments;
            });
            if (stopping_) break;
        }

        // Wifi dropping a moment, or a transcode still starting. Worth
        // several tries before abandoning the film.
        std::vector<uint8_t> data;
        data.reserve(1 << 20);
        HttpResponse response;
        uint64_t fetchMs = 0;

        for (int attempt = 0; attempt < 4 && !stopping_; ++attempt) {
            const size_t have = data.size();
            HttpHeaders headers;
            if (have > 0) {
                headers.push_back({ "Range",
                                    "bytes=" + bj::ToString((long)have) + "-" });
            }

            const uint64_t fetchStart = Platform::NowMs();
            response = Http::GetStreaming(
                segment.url,
                [&](const uint8_t* bytes, size_t length) {
                    if (stopping_) return false;
                    data.insert(data.end(), bytes, bytes + length);
                    return true;
                },
                headers, nullptr,
                // A server that accepts the connection and then sends
                // nothing never reaches the sink, and close() waits on this
                // thread: without this, Stop hangs for the whole timeout.
                [this] { return !stopping_.load(); });
            fetchMs = Platform::NowMs() - fetchStart;

            // A 206 that starts elsewhere would splice the wrong bytes in.
            if (have > 0 && response.status == 206 &&
                response.rangeStart >= 0 && response.rangeStart != (long long)have) {
                LOGF("[net] segment %lu resumed at %ld, asked for %lu: starting over",
                     (unsigned long)index, (long)response.rangeStart,
                     (unsigned long)have);
                data.clear();
                continue;
            }

            // A server ignoring Range answers 200 with the whole file, so
            // the prefix is stale. Only drop it when the body really is a
            // whole file, or a short one leaves nothing behind.
            if (have > 0 && response.status == 200) {
                const size_t got = data.size() - have;
                if (response.contentLength > 0 &&
                    (long long)got >= response.contentLength) {
                    data.erase(data.begin(), data.begin() + have);
                } else {
                    data.resize(have);
                }
            }

            if (stopping_) break;
            if (response.ok() && !data.empty()) break;

            LOGF("[net] segment %lu attempt %d failed (status %ld): %s",
                 (unsigned long)index, attempt + 1, response.status,
                 response.error.c_str());
            // A refusal is an answer. Only a transient one is worth asking
            // again: 408 and 429 say so, and a 5xx may be a transcode still
            // starting. Anything else in the 4xx range will say the same
            // thing three more times.
            if (response.status >= 400 && response.status < 500 &&
                response.status != 408 && response.status != 429) {
                break;
            }
            // Seconds, not milliseconds: the segment is still being written,
            // and the queue holds a minute, so waiting costs nothing.
            bj::SleepMs(1000 * (attempt + 1));
        }

        // The server serves segments at many times realtime, so if fetching
        // one takes longer than the video it contains, the limit is here:
        // either the console's own network throughput or its CPU.
        if (fetchMs > 0) {
            LOGV("[net] segment %ss of video, %lu KB in %lums (%s Mbit/s, %sx realtime)",
                 bj::ToString(segment.duration, 1).c_str(),
                 (unsigned long)(data.size() / 1024),
                 (unsigned long)fetchMs,
                 bj::ToString((double)data.size() * 8.0 / (double)fetchMs / 1000.0, 1).c_str(),
                 bj::ToString(segment.duration * 1000.0 / (double)fetchMs, 1).c_str());
        }

        if (stopping_) break;
        // A segment a couple of percent short loses a slice and the demuxer
        // carries on. One half missing is worse than a pause.
        const bool nearlyComplete =
            !data.empty() && response.contentLength > 0 &&
            (long long)data.size() * 100 >= response.contentLength * 95;
        if (!response.ok() && nearlyComplete) {
            LOGF("[player] segment %lu %lu of %ld bytes after retries, using it",
                 (unsigned long)index, (unsigned long)data.size(),
                 (long)response.contentLength);
        } else if (!response.ok() || data.empty() ||
                   (response.contentLength > 0 &&
                    (long long)data.size() * 2 < response.contentLength)) {
            LOGF("[player] segment %lu failed after retries: %lu of %ld bytes (status %ld)",
                 (unsigned long)index, (unsigned long)data.size(),
                 (long)response.contentLength, response.status);
            setFailed("The stream stopped unexpectedly");
            break;
        }

        {
            bj::ScopedLock lock(segmentMutex_);
            segments_.push_back(std::move(data));
        }
        segmentReadyCv_.notifyOne();
    }

    {
        bj::ScopedLock lock(segmentMutex_);
        downloadComplete_ = true;
    }
    segmentReadyCv_.notifyAll();
}

void Player::decodeThread()
{
    // Opened on the first packet, because which codec the server settled on
    // is something the program map says and the request does not.
    std::unique_ptr<VideoDecoder> decoder = VideoDecoder::Create();
    int  openedVideoType = -1;
    bool videoUsable     = true;

    state_ = State::Buffering;

    TsDemuxer demux;
    uint64_t lastPacketsDropped = 0;
    auto onFrame = [this](const Nv12View& view) {
        decoded_.fetch_add(1);

        // Log the first handful of timestamps and count anything wrong after
        // that. A missing or out-of-order timestamp makes every frame look
        // overdue, which drops frames that were perfectly fine.
        if (view.pts < 0) {
            ptsMissing_.fetch_add(1);
        } else {
            if (lastSeenPts_ != INT64_MIN && view.pts < lastSeenPts_) {
                ptsBackwards_.fetch_add(1);
            }
            if (ptsLogged_ < 6) {
                LOGV("[player] frame %d pts %s (delta %s)", ptsLogged_,
                     bj::ToString((long long)view.pts).c_str(),
                     bj::ToString(lastSeenPts_ == INT64_MIN
                                      ? 0LL : (long long)(view.pts - lastSeenPts_)).c_str());
                ++ptsLogged_;
            }
            lastSeenPts_ = view.pts;
        }

        pushFrame(view);
    };
    // Opened on the first packet rather than here: the demuxer reads the
    // stream type out of the program map, and opening blind picks whichever
    // codec this build prefers whatever the server actually sent.
    int  openedStreamType = -1;
    bool audioUsable = true;

    // Counted so the log can distinguish "no audio arrived" from "audio
    // arrived and would not decode".
    size_t audioSamples = 0, audioBytes = 0, pcmBytes = 0;
    bool   audioReported = false;

    auto onPcm = [&](const uint8_t* pcm, size_t bytes) {
        pcmBytes += bytes;
        bj::ScopedLock lock(audioMutex_);
        if (!audio_.isOpen()) {
            // The format is read from the stream, so the device cannot be
            // opened until the first frame has been decoded.
            if (!audioDecoder_.formatKnown()) return;
            std::string error;
            if (!audio_.open(audioDecoder_.sampleRate(),
                             audioDecoder_.channels(), error)) {
                LOGF("[audio] %s", error.c_str());
                return;
            }
            // The device opens paused, to be released when the picture
            // starts. When the picture's cushion filled before the first
            // sound decoded, which a fast server and a seek make likely,
            // that release went to a device that did not exist yet. The
            // audio clock then never moved and the picture froze on its
            // first frames.
            if (state_.load() == State::Playing && !paused_.load()) {
                audio_.setPaused(false);
                LOGF("[audio] opened after the picture started, released at once");
            }
        }
        audio_.queue(pcm, bytes);
    };

    auto onSample = [&](const TsSample& sample) {
        if (sample.video) {
            if (openedVideoType != (int)sample.streamType) {
                openedVideoType = (int)sample.streamType;
                decoder->close();
                std::string videoError;
                videoUsable = decoder->open(sample.streamType,
                                            BJ_DECODE_MAX_WIDTH,
                                            BJ_DECODE_MAX_HEIGHT, videoError);
                if (videoUsable) {
                    LOGF("[player] decoder: %s", decoder->name());
                } else {
                    LOGF("[player] stream type 0x%02X will not decode: %s",
                         sample.streamType, videoError.c_str());
                    setFailed(videoError);
                }
            }
            if (!videoUsable) return;

            const uint64_t start = Platform::NowMs();
            decoder->decode(sample.data.data(), sample.data.size(),
                            sample.pts, onFrame);
            decodeMs_.fetch_add((int)(Platform::NowMs() - start));
            decodeFrames_.fetch_add(1);
            return;
        }

        // The first audio timestamp anchors the clock everything else is
        // presented against.
        if (!audioClockReady_.load() && sample.pts >= 0) {
            {
                bj::ScopedLock lock(audioMutex_);
                audioStartPts_ = sample.pts;
            }
            audioClockReady_.store(true);
            LOGF("[audio] clock starts at pts %s", bj::ToString((long long)sample.pts).c_str());
        }
        if (openedStreamType != (int)sample.streamType) {
            openedStreamType = (int)sample.streamType;
            std::string audioError;
            audioUsable = audioDecoder_.open(sample.streamType, audioError);
            if (audioUsable) {
                LOGF("[audio] decoding stream type 0x%02X", sample.streamType);
            } else {
                // Not fatal: a silent film beats no film.
                LOGF("[audio] stream type 0x%02X will not decode: %s",
                     sample.streamType, audioError.c_str());
            }
        }
        if (!audioUsable) return;

        ++audioSamples;
        audioBytes += sample.data.size();
        audioDecoder_.decode(sample.data.data(), sample.data.size(), onPcm);

        if (!audioReported && audioSamples >= 40) {
            audioReported = true;
            LOGV("[audio] %lu packets, %lu KB fed, %lu KB of PCM out",
                 (unsigned long)audioSamples, (unsigned long)(audioBytes / 1024),
                 (unsigned long)(pcmBytes / 1024));
        }
    };

    for (;;) {
        std::vector<uint8_t> segment;
        {
            bj::Lock lock(segmentMutex_);
            segmentReadyCv_.wait(lock, [this] {
                return stopping_.load() || !segments_.empty() || downloadComplete_;
            });
            if (stopping_) break;
            if (segments_.empty()) {
                if (downloadComplete_) break;
                continue;
            }
            segment = std::move(segments_.front());
            segments_.pop_front();
        }
        segmentSpaceCv_.notifyOne();

        demux.feed(segment.data(), segment.size(), onSample);

        // Lost transport packets cost whole slices, which the decoder
        // conceals as blocks of flat color.
        const uint64_t droppedNow = demux.packetsDropped();
        if (droppedNow != lastPacketsDropped) {
            LOGV("[demux] %lu transport packet(s) dropped (%lu total)",
                 (unsigned long)(droppedNow - lastPacketsDropped),
                 (unsigned long)droppedNow);
            lastPacketsDropped = droppedNow;
        }

        if (!tablesReported_ && demux.tablesReady()) {
            tablesReported_ = true;
            LOGV("[demux] video pid %d type 0x%02X, audio pid %d type 0x%02X",
                 demux.videoPid(), demux.videoStreamType(),
                 demux.audioPid(), demux.audioStreamType());
            if (demux.audioPid() < 0) {
                LOGF("[demux] no audio stream in this transport stream");
            }
        }

        if (stopping_) break;
    }

    demux.flush(onSample);
    decoder->flush(onFrame);

    if (!stopping_) {
        LOGV("[player] stream complete: %d decoded, %d dropped, "
             "%d without a timestamp, %d arrived out of order, %d reordered",
             decoded_.load(), dropped_.load(),
             ptsMissing_.load(), ptsBackwards_.load(), reordered_.load());
        state_ = State::Ended;
    }
}

void Player::pushFrame(const Nv12View& view)
{
    // Sound only. Decoding still happens, because H.264 needs every frame to
    // make sense of the next one, but nothing is kept.
    if (!videoWanted_.load()) return;

    // How many frames of this size fit the budget. Known only once a frame
    // has been seen, since it depends on what the server actually sent.
    const size_t frameBytes =
        (size_t)view.lumaStride * view.height * 3 / 2;
    if (frameBytes > 0 && queueLimit_ == 0) {
        size_t limit = kFrameQueueBytes / frameBytes;
        if (limit < kMinQueuedFrames) limit = kMinQueuedFrames;
        if (limit > kMaxQueuedFrames) limit = kMaxQueuedFrames;
        queueLimit_ = limit;
        framesBeforeStart_ = std::max(kMinFramesBeforeStart, limit / 3);
        LOGV("[player] %lu frame queue at %s MB each, %s MB total",
             (unsigned long)queueLimit_,
             bj::ToString((double)frameBytes / 1e6, 2).c_str(),
             bj::ToString((double)(queueLimit_ * frameBytes) / 1e6, 0).c_str());
    }

    Nv12Frame frame;
    {
        bj::Lock lock(mutex_);

        // Block while the queue is full: this is what paces the downloader
        // to playback speed instead of pulling the whole movie at line rate.
        spaceCv_.wait(lock, [this] {
            return stopping_.load() || frames_.size() < queueLimit_;
        });
        if (stopping_) return;

        if (!pool_.empty()) {
            frame = std::move(pool_.back());
            pool_.pop_back();
        }
    }

    // Copy outside the lock: the decoder is about to overwrite its buffer,
    // and holding the mutex across the copy would stall whichever thread is
    // trying to display a frame.
    frame.copyFrom(view);

    bj::ScopedLock lock(mutex_);
    if (stopping_) return;

    // B-frames arrive out of presentation order, so insert by timestamp.
    // The DPB bounds the depth, so the walk from the back is short.
    if (frame.pts < 0 || frames_.empty() || frames_.back().pts <= frame.pts) {
        frames_.push_back(std::move(frame));
    } else {
        auto at = frames_.end();
        while (at != frames_.begin()) {
            auto previous = at;
            --previous;
            if (previous->pts <= frame.pts) break;
            at = previous;
        }
        frames_.insert(at, std::move(frame));
        reordered_.fetch_add(1);
    }
}

bool Player::nextFrame(Nv12Frame& out)
{
    bj::Lock lock(mutex_);
    if (frames_.empty()) return false;

    const State current = state_.load();

    // Hold the first frames back until there is a cushion, then start.
    if (current == State::Buffering) {
        if (frames_.size() < framesBeforeStart_) return false;
        basePts_      = frames_.front().pts;
        clockStartMs_ = Platform::NowMs();
        pausedTotalMs_ = 0;
        pausedAtMs_    = -1;
        state_ = State::Playing;

        // Release the audio device now, so sound and picture start together
        // rather than audio running ahead through the whole pre-roll.
        {
            bj::ScopedLock audioLock(audioMutex_);
            audio_.setPaused(false);
        }
        LOGV("[player] starting playback at video pts %s",
             bj::ToString((long long)basePts_).c_str());
    } else if (current != State::Playing && current != State::Ended) {
        return false;
    }

    if (paused_) return false;

    // Prefer the audio clock. It is derived from what the device has
    // actually played, so video cannot drift away from the sound.
    int64_t elapsedMs;
    int64_t audioStart = -1;
    double  audioPlayed = 0.0;
    bool    audioUsable = false;
    if (audioClockReady_.load()) {
        bj::ScopedLock lock(audioMutex_);
        if (audio_.isOpen()) {
            audioStart  = audioStartPts_;
            audioPlayed = audio_.playedSeconds();
            audioUsable = true;
        }
    }

    if (audioUsable) {
        const int64_t audioPts =
            audioStart + (int64_t)(audioPlayed * (double)kTimescale);
        elapsedMs = ((audioPts - basePts_) * 1000) / kTimescale;
    } else {
        const uint64_t now = Platform::NowMs();
        elapsedMs = (int64_t)(now - clockStartMs_) - (int64_t)pausedTotalMs_;
    }

    // Where playback has reached, on the stream's own clock. Audio and video
    // timestamps share it, so they are compared directly rather than through
    // elapsed time.
    int64_t masterPts;
    if (audioUsable) {
        masterPts = audioStart + (int64_t)(audioPlayed * (double)kTimescale);
    } else {
        const uint64_t now = Platform::NowMs();
        const int64_t elapsedMs =
            (int64_t)(now - clockStartMs_) - (int64_t)pausedTotalMs_;
        masterPts = basePts_ + (elapsedMs * kTimescale) / 1000;
    }

    bool haveFrame = false;
    // Take every frame whose time has passed, keeping only the last, so
    // falling behind drops frames rather than playing in slow motion.
    while (!frames_.empty()) {
        if (frames_.front().pts > masterPts) break;

        if (haveFrame) dropped_.fetch_add(1);

        // Back to the pool rather than freed, so the next frame reuses
        // them. Bounded, or it grows to the size of the queue.
        if (out.valid() && pool_.size() < 4) pool_.push_back(std::move(out));
        else out = Nv12Frame();
        out = std::move(frames_.front());
        frames_.pop_front();
        haveFrame = true;
    }

    if (haveFrame) {
        lock.unlock();
        spaceCv_.notifyOne();
    }
    return haveFrame;
}

void Player::setPaused(bool paused)
{
    if (paused == paused_.load()) return;

    audio_.setPaused(paused);

    if (paused) {
        pausedAtMs_ = (int64_t)Platform::NowMs();
    } else if (pausedAtMs_ >= 0) {
        // Discount the paused time so the clock does not jump forward.
        pausedTotalMs_ += (uint64_t)((int64_t)Platform::NowMs() - pausedAtMs_);
        pausedAtMs_ = -1;
    }
    paused_ = paused;
}

double Player::positionSeconds() const
{
    if (audioOnly_.load()) {
        // What the device has actually played since the fetch began, plus
        // wherever in the track that was. There are no frame timestamps to
        // count here, so this is the only honest answer.
        bj::ScopedLock lock(audioMutex_);
        if (audioSeekTo_ >= 0.0) return audioSeekTo_;
        return audioBase_ + (audio_.isOpen() ? audio_.playedSeconds() : 0.0);
    }
    if (state_.load() != State::Playing && state_.load() != State::Paused) return 0.0;
    const uint64_t now = (pausedAtMs_ >= 0) ? (uint64_t)pausedAtMs_ : Platform::NowMs();
    const int64_t elapsedMs = (int64_t)(now - clockStartMs_) - (int64_t)pausedTotalMs_;
    return elapsedMs > 0 ? (double)elapsedMs / 1000.0 : 0.0;
}

int Player::queuedFrames()
{
    bj::ScopedLock lock(mutex_);
    return (int)frames_.size();
}

double Player::bufferedAudioSeconds()
{
    bj::ScopedLock lock(audioMutex_);
    return audio_.bufferedSeconds();
}

int Player::bufferedSegments()
{
    bj::ScopedLock lock(segmentMutex_);
    return (int)segments_.size();
}
