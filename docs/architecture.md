# Architecture

```
src/core        client, playback, HTTP, threading
src/ui          screens, drawing, artwork cache
src/platform    what differs
  wiiu/         hardware H.264, GX2 video
  xenon/        software H.264, XDK filesystem and networking
  xbox/         software H.264, XDK filesystem and networking
  android/      MediaCodec, video and audio
  desktop/      macOS and Android host services, and where a change is
                tried first
```

`src/core` and `src/ui` are shared. Adding a platform means implementing
`core/platform.h`, `core/http.h`, `core/video_decoder.h` and `core/audio_output.h`.

`src/core/features.h` is where each target declares its ceilings and what it
cannot do, so a feature is written once and gated in one place.

## Adding a file

`mk/sources.mk` names every source file, once. CMake reads it through
`bj_sources`, and the two console Makefiles include it directly, so a new
file is added there and nowhere else.

Put it in `BJ_CORE` or `BJ_APP` if every target compiles it, which is the
usual case. A backend that guards its whole body on a feature macro counts
as shared: it compiles to nothing where the feature is off, and that is
cheaper than another list to keep in step. Only something that would collide
at link, a platform layer or a decoder, needs a list of its own.

## Servers

`JellyfinClient` is the library: browse, playback, watch state, favorites.
`SeerrClient` is what the library does not have: discovery and requests. Its
results are shaped as `JfItem` so the same grid, artwork cache and detail
screen draw them, with `MediaSource` saying which one an item came from.

Anything Seerr reports as already in the library arrives carrying its Jellyfin
id, so it becomes an ordinary library item and plays.

Both are stored per server, and as a pair: a Jellyfin server and the Seerr
beside it are saved and restored together.

## Playback

A download thread pulls HLS segments. A decode thread demuxes and decodes into
a bounded frame queue, ordered by timestamp because B-frames arrive out of
presentation order. The main thread draws whichever frame is due. Audio runs on
its own thread and its timestamps are the clock.

Music takes none of that. `Player::openAudio` is one HTTP GET fed straight into
the decoder: no demuxer, no video decoder, no frame queue. The server is asked
for a container this build reads as a run of frames, so what arrives is either
the file untouched or a conversion to MP3. Position comes from what the device
has actually played, since there are no timestamps to count, and moving within
a track is a byte range rather than a new transcode.

Which decoder is opened is decided by the first packet, not by the request:
the demuxer reads the codec out of the program map, and a build that asked for
one thing can be sent another.

## Video

| | Wii U | Xbox 360 | Xbox |
| --- | --- | --- | --- |
| Decode | hardware H.264 | libavcodec 54, software, 4 threads | libavcodec 54, software, 1 thread |
| Color | CPU | GPU, SDL's YUV shader | GPU, NV2A packed YUY2 |
| Drawn by | GX2 directly | SDL | SDL |
| Cap | 480p | 720p | 480p |

macOS decodes with the system libavcodec and Android with MediaCodec, both in
hardware where the device has it, and neither asks for a ceiling. Both take
HEVC as well as H.264, which is the difference between a server copying a
stream and re-encoding it. The consoles are H.264 only and say so, so the
server converts for them.

HEVC needed more than a different codec name: the demuxer takes stream type
0x24 as well as 0x1B, and MediaCodec wants VPS, SPS and PPS concatenated into
one `csd-0` where H.264 wants SPS and PPS in two, with the NAL type in six bits
of a two byte header rather than five of one.

The Wii U draws video itself because SDL's renderer there takes RGB only, and
converting on the CPU costs 25ms of a 41.7ms frame. It is drawn after the
interface, since that path leaves GPU state bound that SDL believes is its own.

The Xbox 360 has no H.264 decoder and nothing can transcode into the one format
it does decode, so it decodes in software and hands the planes to SDL. That
needs three SDL2x360 fixes, see [../patches/README.md](../patches/README.md).

The original Xbox decodes in software too, on one core, with libavcodec's MMX
and SSE paths built in. It packs the decoder's planes into YUY2 and lets the
NV2A convert to RGB in the texture unit under `D3DRS_YUVENABLE`, which is
cheaper than converting on a 733 MHz Pentium III. `_XBOX` is defined on both
Xboxes and `_XENON` only on the 360, so anything meaning "the 360" tests
`_XENON`.

## Text and artwork

SDL_ttf on the Wii U and desktop, stb_truetype on both Xboxes and Android,
behind one interface.

Posters are requested at the size they are drawn, downloaded on a pool thread,
decoded and uploaded a few per frame, and cached on disk.

Layout happens in units rather than pixels. A console fixes its own size, a
phone is fixed by orientation, and a desktop window lays out in points so the
UI is the same size to the eye on any display. `Renderer::setPixelScale` then
cuts glyphs and asks for artwork at what the display really is, so scaling the
layout up does not make it soft.

## Input

Controllers and keyboards move a focus ring. Touch and mice do not: they name
what they want. Every screen records where it drew things into a hit zone list
during the draw pass, and a tap tests the list the previous frame left behind,
which is current because the layout only moves in response to input.

A tap puts the focus on what was touched and then does what Accept would have
done there, so nothing below the pointer layer knows touch exists. Touch
arrives as mouse events, so a finger, a trackpad and the Wii U GamePad's
screen all take the same path.

## Playback selection

`POST /Items/{id}/PlaybackInfo` carries a device profile built from
`features.h`, so the server answers about this build rather than describing
the file. It returns every version and every track, which is what the audio,
subtitle and version pickers are built from.

Declaring the text subtitle formats as `External` is what makes the server
hand a subtitle over as a file instead of re-encoding the picture to burn it
in. Bitmap tracks have no such option and are burned in.

## Toolchain

Both Xbox builds go through [OXDK](https://github.com/MrMilenko/OXDK). Two of
its LLVM patches exist because of this client: variadic doubles and 64 bit
integers each need the single 64 bit register that shares their argument slot.

The original Xbox links the XDK, whose kernel imports are stdcall, so OXDK
compiles with `-fdefault-calling-conv=stdcall`. libavcodec's assembly is cdecl,
so `mk/ffmpeg.mk` builds that tree cdecl instead. `FFMPEG_SIMD=0` drops the
assembly entirely, which is the way to tell a decoder fault from a bad input.

Both Xbox makefiles compile to objects beside their sources, so the two targets
share one object tree. `scripts/build.sh` records which target owns it and
empties it on a switch. Header dependencies come from `-MMD -MP`, which OXDK's
own pattern rules do not carry.
