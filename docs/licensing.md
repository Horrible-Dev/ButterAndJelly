# Licensing

`SPDX-License-Identifier: GPL-2.0-or-later`, full text in
[LICENSE](../LICENSE). Covers `src`, the build system, the scripts and the
documentation.

## Third party

All GPL-2.0-or-later compatible.

| | license | stated in |
| --- | --- | --- |
| FFmpeg 1.1 | LGPL-2.1-or-later | each source header, `CONFIG_GPL 0` |
| SDL2x360 | zlib | each source header |
| RXDK-SDL2x | zlib | each source header |
| cJSON | MIT | `third_party/cJSON/LICENSE` |
| minimp3 | CC0 | top of `minimp3.h` |
| stb | MIT or public domain | foot of each header |
| OXDK | public domain | its own repository |
| SDL2 2.32 | zlib | `third_party/SDL2-android/LICENSE.txt` |
| libcurl 8.11 | curl (MIT style) | `third_party/curl/COPYING` |
| Mbed TLS 3.6 | Apache-2.0 or GPL-2.0-or-later | `third_party/mbedtls/LICENSE` |

The last three are vendored for Android alone, which has to carry its own:
the other targets take them from the system or from devkitPro.

`assets/cacert.pem` is the CA bundle curl publishes at
<https://curl.se/docs/caextract.html>, extracted from Mozilla's NSS
`certdata.txt`, which NSS distributes under MPL-2.0. The bundle carries no
notice of its own. It is data rather than code, and is what lets HTTPS be
verified where the platform has no trust store to borrow.

Noto Sans under `assets/fonts` is SIL OFL; the text ships beside it.

The input glyph fonts under `assets/fonts` are Kenney's Input Prompts, CC0,
from <https://kenney.nl/assets/input-prompts>. CC0 asks for nothing, but the
credit is deserved. These are the controller and key symbols the hint bar
draws, and nothing else.

`assets/fonts/MaterialIcons-Regular.ttf` is Google's Material Icons,
Apache-2.0, from <https://github.com/google/material-design-icons>. The
licence ships beside it as `MATERIAL-APACHE-2.0.txt`. Taken from Google
rather than from any of the projects that repackage them, so nothing else
comes along with it. Everything the interface draws that is not a controller
prompt is a glyph from this one file.

Icons under `assets/icons`. Only four are left: the rest became glyphs when
the icon font arrived, which took a folder of pictures and a fetch-and-convert
step down to one file.

`assets/icons/tmdb.png` is TMDB's own wordmark, converted at 1435 by 120
from the `blue_long_1` SVG they publish at
<https://www.themoviedb.org/about/logos-attribution>. All five of their
variants are wordmarks rather than icons, so it is drawn at its own aspect
on a line of its own where it can be read, rather than shrunk into a button
where it cannot. The long one was chosen over the short one because the
short one ends in a bar that reads as a stray blob at this size. Their trademark, used
to credit them and to point at their page for a title, which is what the
attribution asks for.

Artwork on a request server's pages is not the request server's. Seerr hands
back TMDB image paths and the client fetches them from `image.tmdb.org`, so
the pictures on those pages are TMDB's and their terms apply to us and not
only to Seerr. The About screen carries "This product uses the TMDB API but
is not endorsed or certified by TMDB", which their terms require, and their
logo is owed as well once there is somewhere sensible to put it. Where the
watch provider work adds availability data, that comes from JustWatch
through TMDB and carries its own credit on the block that shows it.

| | source | license |
| --- | --- | --- |
| `jellyfin.png` | the Jellyfin project | CC BY-SA 4.0 |
| `seerr.png` | the Seerr project | its own, see below |
| `menu.png` and `tomato.png` | this project | GPL-2.0-or-later |
| `app.png` and the `wiiu-` images | this project | GPL-2.0-or-later |

The service marks were rasterized from SVG and are otherwise unaltered. The
app icon and the Wii U images are the same artwork at different sizes.

`menu.png` and `tomato.png` are this project's own. The first is a hamburger
menu that is an actual hamburger. The second exists so this project never
ships the Rotten Tomatoes mark: that is a trademark of Fandango, and a
GPL-compatible license on somebody else's copy of it would not change that.

Every service icon here is used to name the service it belongs to, which is
nominative use rather than any claim to the mark.

## Linked at build time

Not vendored here, but statically linked into a release binary and so covered
by the same obligation. The Wii U build takes these from devkitPro.

| | license |
| --- | --- |
| libmpg123 | LGPL-2.1-or-later |
| mbed TLS | Apache-2.0 or GPL-2.0-or-later |
| libcurl | curl (MIT style) |
| SDL2, SDL2_ttf, SDL2_image | zlib |
| FreeType | FTL or GPL-2.0-or-later |
| libpng, libjpeg-turbo, zlib | their own permissive terms |

Android links none of these from a system. It builds SDL2, curl and Mbed TLS
from `third_party/`, and decodes with the platform's own MediaCodec, so no
codec library ships in the APK at all.

## Binaries

A release binary is a GPL work: recipients are entitled to the corresponding
source, which is this repository at the commit it was built from, including
its submodules. Both Xbox binaries statically link LGPL FFmpeg and the Wii U
binary statically links LGPL libmpg123; for those, the LGPL's relinking
requirement is met by the same source plus the published build scripts.

No console SDK is included and none of them are ours to give.
