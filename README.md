# Butter and Jelly

A Jellyfin client for consoles and computers. One app and one design across a
MacBook, a phone, a Wii U, an Xbox 360 and an original Xbox.

> [!WARNING]
> **Beta software.** It runs, it plays, and it has rough edges. Expect bugs
> and expect things to move between releases. Nothing here writes to your
> library, but it can surprise you.
>
> Found something broken, or want to help? **[Join the Discord](https://discord.gg/fXNqnpaNay)**

**Wii U**

<img src="docs/screenshots/wiiu-shows.png" width="420"> <img src="docs/screenshots/wiiu-episodes.png" width="420">
<img src="docs/screenshots/wiiu-playback.png" width="420"> <img src="docs/screenshots/wiiu-gamepad.png" width="420">

The last one is the GamePad. It mirrors playback or takes it on its own.

**Xbox 360**

<img src="docs/screenshots/xbox360-home.png" width="420"> <img src="docs/screenshots/xbox360-library.png" width="420">
<img src="docs/screenshots/xbox360-playback.png" width="420">

All captured on hardware.

## What it does

Browse and search your libraries, resume what you started, and play films,
shows and music. Sort and filter, pick audio and subtitle tracks, jump by
chapter, mark favorites, and switch between servers without signing out.

Search asks everything you have set up at once and groups what comes back by
what you can do with it: what is in your library, what is streaming
elsewhere, and what you can ask for.

Open something your library does not have and the page still fills in: cast,
overview, ratings and what else is like it. Where you can watch it appears
underneath, split into what is included with a service you already pay for
and what you would be buying.

Profiles hold your region, the services you subscribe to and your servers.
Everything beyond a Jellyfin server is optional; the app works the same
without it and says what each addition would give you.

## Platforms

| | macOS | Android | Wii U | Xbox 360 | Xbox |
| --- | --- | --- | --- | --- | --- |
| Browse, search, resume | yes | yes | yes | yes | yes |
| Quick Connect or password | yes | yes | yes | yes | yes |
| Several servers | yes | yes | yes | yes | yes |
| Sort, filter, favorites | yes | yes | yes | yes | yes |
| Audio, subtitle and version picking | yes | yes | yes | yes | yes |
| Chapters | yes | yes | yes | yes | yes |
| Collections and box sets | yes | yes | yes | yes | yes |
| Music | yes | yes | yes | yes | yes |
| Seerr: discover and request | yes | yes | yes | yes | yes |
| Where to watch | yes | yes | no | no | no |
| Pointer | mouse | touch | GamePad | no | no |
| Video | source | source | up to 480p | up to 720p | up to 480p |
| Video codecs | H.264, HEVC | H.264, HEVC | H.264 | H.264 | H.264 |
| Film audio | AAC, MP3 | AAC, MP3 | MP3 | MP3 | MP3 |

Source means no ceiling is requested, so a server that can copy the stream
does. Consoles ask for what they can decode.

Music plays everywhere. MP3 is handed over untouched and anything else is
converted on the way out.

## Getting it

One archive per console on the [releases page](../../releases), with install
notes inside.

**Wii U.** Aroma. Drop `butterandjelly.wuhb` in `sd:/wiiu/apps/`.

**Xbox 360.** A console that runs unsigned code. Copy `butterandjelly/` to the
hard disk and launch `default.xex`. It keeps settings and cached posters
beside itself, so put it somewhere writable.

**Xbox.** A modded console. Copy `butterandjelly/` to the hard disk and launch
`default.xbe`. Somewhere writable, as above.

**macOS.** `scripts/package-macos.sh` builds the app bundle. It is signed ad
hoc, so any other Mac will want it signed properly.

**Android.** `scripts/build.sh android` builds the APK. Phones, tablets and
Android TV.

## Setting up

The app opens on your servers. Add one by letting it look on the network or
by typing an address, then sign in with Quick Connect or a password,
whichever the server offers.

Broadcast discovery does not cross a subnet. For a server it cannot see, put
a `server.txt` next to the app or in its `data` folder:

```
http://192.168.1.10:8096
```

HTTPS works on macOS, Android and the Wii U. Both Xboxes are `http://` only.

Jellyfin 10.8 through 12.x.

## Optional extras

**Seerr**, for requesting what your library does not have. Three ways to
point at one, under Settings:

| | |
| --- | --- |
| Automatic | Finds Seerr beside Jellyfin and signs in with the same account. |
| Same account, my address | You give the address and it signs in with the Jellyfin account. For a Seerr behind a reverse proxy. |
| Its own account | Address, user name and password. |

**A TMDB key**, in your profile. Free, and it adds where a title is
streaming, including rentals, along with discovery for anyone without a
request server.

## Building

```sh
git clone --recursive https://github.com/MrMilenko/ButterAndJelly
cd ButterAndJelly
scripts/build.sh
```

[docs/building.md](docs/building.md) for what each console needs, and
[docs/architecture.md](docs/architecture.md) for how it fits together.

## Not affiliated

An unofficial client, not affiliated with, endorsed by or supported by the
Jellyfin or Seerr projects. Their names and marks belong to them.

This product uses the TMDB API but is not endorsed or certified by TMDB.

## License

GPL-2.0-or-later, see [LICENSE](LICENSE) and
[docs/licensing.md](docs/licensing.md). No console SDK is included.
