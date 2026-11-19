#!/usr/bin/env sh
# Build Butter and Jelly.
#
#   scripts/build.sh              every console
#   scripts/build.sh wiiu         Wii U only
#   scripts/build.sh xenon        Xbox 360 only
#   scripts/build.sh xbox         Original Xbox only
#   scripts/build.sh android      Android APK, for sideloading
#   scripts/build.sh android-release  signed .aab, for Play
#   scripts/build.sh android-apk      signed .apk, for handing to somebody
#   scripts/build.sh clean        remove build output
#
# Requirements are checked before anything is built, and each one names what to
# install if it is missing. See docs/building.md.

set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

VERSION=$(sed -n 's/^#define BJ_APP_VERSION *"\([^"]*\)".*/\1/p' src/core/platform.h)
OUT=$ROOT/dist

die() { echo "$*" >&2; exit 1; }

have() { command -v "$1" >/dev/null 2>&1; }

check_wiiu() {
    [ -n "$DEVKITPRO" ] || DEVKITPRO=/opt/devkitpro
    [ -d "$DEVKITPRO" ] || die "devkitPro not found at $DEVKITPRO.
Install devkitPPC and the wut and wiiu-sdl2 packages with devkitPro pacman:
  https://devkitpro.org/wiki/Getting_Started
Then set DEVKITPRO if it is not at /opt/devkitpro."
    [ -f "$DEVKITPRO/cmake/WiiU.cmake" ] || die "$DEVKITPRO has no cmake/WiiU.cmake. Install the wut package."
    have cmake || die "cmake is needed for the Wii U build."
    have ninja || die "ninja is needed for the Wii U build."
    export DEVKITPRO
    export DEVKITPPC=${DEVKITPPC:-$DEVKITPRO/devkitPPC}
}

check_xenon() {
    [ -n "$OXDK_DIR" ] || OXDK_DIR=$ROOT/third_party/OXDK
    [ -f "$OXDK_DIR/oxdk.mk" ] || die "OXDK not found at $OXDK_DIR.
It is a submodule of this repository:
  git submodule update --init
Or clone it yourself and set OXDK_DIR:
  git clone https://github.com/MrMilenko/OXDK"
    have make || die "make is needed for the Xbox 360 build."
    export OXDK_DIR
    # OXDK finds the compiler and the XDK. Ask it before building, so a missing
    # piece is named here rather than part way through a link.
    "$OXDK_DIR/scripts/doctor.sh" >/dev/null 2>&1 || true
    if [ -z "$XDK_DIR" ] && [ ! -d "$HOME/xdk360" ] && [ ! -d "$HOME/xdk360-extract" ]; then
        echo "warning: no Xbox 360 XDK found. Set XDK_DIR. See docs/building.md." >&2
    fi
}

build_wiiu() {
    check_wiiu
    echo "Building for the Wii U"
    cmake -S . -B build/wiiu -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/WiiU.cmake" \
        -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build build/wiiu -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
    package_wiiu
}

# One archive per console, each holding only what that console needs and its
# own instructions.
package_wiiu() {
    stage=$OUT/butterandjelly-$VERSION-wiiu
    rm -rf "$stage"; mkdir -p "$stage"
    cp build/wiiu/butterandjelly.wuhb "$stage/"
    sed -e "s/@VERSION@/$VERSION/" packaging/README.wiiu.txt > "$stage/README.txt"
    cp packaging/server.txt.example packaging/seerr.txt.example "$stage/"
    (cd "$OUT" && rm -f "butterandjelly-$VERSION-wiiu.zip" &&
     zip -qr "butterandjelly-$VERSION-wiiu.zip" "butterandjelly-$VERSION-wiiu")
    rm -rf "$stage"
    echo "  $OUT/butterandjelly-$VERSION-wiiu.zip"
}

check_xbox() {
    [ -n "$OXDK_DIR" ] || OXDK_DIR=$ROOT/third_party/OXDK
    [ -f "$OXDK_DIR/oxdk.mk" ] || die "OXDK not found at $OXDK_DIR.
It is a submodule of this repository:
  git submodule update --init
Or clone it yourself and set OXDK_DIR:
  git clone https://github.com/MrMilenko/OXDK"
    have make || die "make is needed for the original Xbox build."
    have nasm || die "nasm is needed for libavcodec's x86 assembly.
Build without it using FFMPEG_SIMD=0, at about half the decode speed."
    export OXDK_DIR
    # The 2003 XDK is not redistributable, so the submodule ships without it.
    if [ -z "$XDK_DIR" ] && [ ! -f "$OXDK_DIR/xbox/xdk/lib/xboxkrnl.lib" ]; then
        die "No Xbox XDK found. Copy its lib/*.lib and include/ into
  $OXDK_DIR/xbox/xdk/
or set XDK_DIR to a directory holding lib/xboxkrnl.lib. See docs/building.md."
    fi
    [ -n "$XDK_DIR" ] && export XDK_DIR
    "$OXDK_DIR/scripts/doctor.sh" >/dev/null 2>&1 || true
}

build_xbox() {
    check_xbox
    use_object_tree xbox
    echo "Building for the original Xbox"
    make -f Makefile.xbox -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
    package_xbox
}

package_xbox() {
    stage=$OUT/butterandjelly-$VERSION-xbox
    rm -rf "$stage"; mkdir -p "$stage/butterandjelly/fonts" "$stage/butterandjelly/icons"
    cp bin/default.xbe "$stage/butterandjelly/"
    cp assets/fonts/NotoSans-*.ttf assets/fonts/input_xbox.ttf \
       assets/fonts/MaterialIcons-Regular.ttf \
       assets/fonts/OFL.txt assets/fonts/KENNEY-CC0.txt \
       assets/fonts/MATERIAL-APACHE-2.0.txt "$stage/butterandjelly/fonts/"
    sed -e "s/@VERSION@/$VERSION/" packaging/README.xbox.txt > "$stage/README.txt"
    cp assets/icons/jellyfin.png assets/icons/seerr.png \
       assets/icons/menu.png assets/icons/tomato.png \
       "$stage/butterandjelly/icons/"
    cp packaging/server.txt.example packaging/seerr.txt.example "$stage/butterandjelly/"
    (cd "$OUT" && rm -f "butterandjelly-$VERSION-xbox.zip" &&
     zip -qr "butterandjelly-$VERSION-xbox.zip" "butterandjelly-$VERSION-xbox")
    rm -rf "$stage"
    echo "  $OUT/butterandjelly-$VERSION-xbox.zip"
}


# Both Xbox makefiles compile to objects beside their sources, so the targets
# share one tree. Switching between them has to empty it.
STAMP=$ROOT/.build-target
use_object_tree() {
    if [ "$(cat "$STAMP" 2>/dev/null)" != "$1" ]; then
        find src third_party -name '*.o' -delete 2>/dev/null || true
        find src third_party -name '*.d' -delete 2>/dev/null || true
    fi
    echo "$1" > "$STAMP"
}

build_xenon() {
    check_xenon
    use_object_tree xenon
    echo "Building for the Xbox 360"
    make -f Makefile.xenon -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
    package_xenon
}

package_xenon() {
    stage=$OUT/butterandjelly-$VERSION-xbox360
    rm -rf "$stage"; mkdir -p "$stage/butterandjelly/fonts" "$stage/butterandjelly/icons"
    cp default.xex "$stage/butterandjelly/"
    cp assets/fonts/NotoSans-*.ttf assets/fonts/input_xbox.ttf \
       assets/fonts/MaterialIcons-Regular.ttf \
       assets/fonts/OFL.txt assets/fonts/KENNEY-CC0.txt \
       assets/fonts/MATERIAL-APACHE-2.0.txt "$stage/butterandjelly/fonts/"
    sed -e "s/@VERSION@/$VERSION/" packaging/README.xbox360.txt > "$stage/README.txt"
    cp assets/icons/jellyfin.png assets/icons/seerr.png \
       assets/icons/menu.png assets/icons/tomato.png \
       "$stage/butterandjelly/icons/"
    cp assets/cacert.pem "$stage/butterandjelly/"
    cp packaging/server.txt.example packaging/seerr.txt.example "$stage/butterandjelly/"
    (cd "$OUT" && rm -f "butterandjelly-$VERSION-xbox360.zip" &&
     zip -qr "butterandjelly-$VERSION-xbox360.zip" "butterandjelly-$VERSION-xbox360")
    rm -rf "$stage"
    echo "  $OUT/butterandjelly-$VERSION-xbox360.zip"
}

check_android() {
    [ -n "$ANDROID_HOME" ] || ANDROID_HOME=/opt/homebrew/share/android-commandlinetools
    [ -d "$ANDROID_HOME/platforms/android-36" ] || die "No Android 36 platform.
Play requires apps to target API 36:
  sdkmanager 'platforms;android-36' 'build-tools;36.0.0'"
    [ -d "$ANDROID_HOME/ndk" ] || die "No Android NDK under $ANDROID_HOME/ndk.
Install the command line tools and the NDK, then set ANDROID_HOME:
  brew install --cask android-commandlinetools
  sdkmanager 'platforms;android-36' 'build-tools;36.0.0' 'ndk;27.2.12479018'"
    [ -d "$ROOT/third_party/SDL2-android/src" ] || die "SDL2 is not vendored at
  $ROOT/third_party/SDL2-android"
    echo "sdk.dir=$ANDROID_HOME" > "$ROOT/android/local.properties"
}

build_android() {
    check_android
    echo "Building for Android"
    (cd "$ROOT/android" && ./gradlew --quiet assembleDebug)
    mkdir -p "$OUT"
    cp android/app/build/outputs/apk/debug/app-debug.apk \
       "$OUT/butterandjelly-$VERSION-android.apk"
    echo "  $OUT/butterandjelly-$VERSION-android.apk"
}

# Play takes a bundle rather than an APK, and will not take an unsigned one.
# Both release targets need the upload key, and neither should get halfway
# through a build before saying so.
check_android_signing() {
    [ -f "$ROOT/android/keystore.properties" ] || die \
"No signing key. Create one, then write android/keystore.properties:

  keytool -genkey -v -keystore ~/butterandjelly-upload.jks \\
      -alias upload -keyalg RSA -keysize 2048 -validity 10000

  storeFile=/Users/you/butterandjelly-upload.jks
  storePassword=...
  keyAlias=upload
  keyPassword=...

Keep the keystore somewhere backed up and out of this repository."
}

build_android_release() {
    check_android
    check_android_signing
    echo "Building the Android release bundle"
    (cd "$ROOT/android" && ./gradlew --quiet bundleRelease)
    mkdir -p "$OUT"
    cp android/app/build/outputs/bundle/release/app-release.aab \
       "$OUT/butterandjelly-$VERSION.aab"
    echo "  $OUT/butterandjelly-$VERSION.aab"
}

# The same build as the bundle, packaged so it can be handed to somebody
# directly. Every architecture in one file, because whoever is sideloading it
# should not have to know which one their phone is.
build_android_apk() {
    check_android
    check_android_signing
    echo "Building the Android release APK"
    (cd "$ROOT/android" && ./gradlew --quiet assembleRelease)
    mkdir -p "$OUT"
    cp android/app/build/outputs/apk/release/app-release.apk \
       "$OUT/butterandjelly-$VERSION.apk"
    echo "  $OUT/butterandjelly-$VERSION.apk"
}

case "${1:-all}" in
    wiiu)   build_wiiu ;;
    android|bionic) build_android ;;
    android-release) build_android_release ;;
    android-apk) build_android_apk ;;
    xenon|xbox360|360) build_xenon ;;
    xbox|ogxbox) build_xbox ;;
    clean)  rm -rf build build-android dist bin default.xex android/build android/app/build android/app/.cxx; find src third_party -name '*.o' -delete 2>/dev/null || true; find src third_party -name '*.d' -delete 2>/dev/null || true; rm -f "$ROOT/.build-target"; echo "cleaned" ;;
    all)    build_wiiu; build_xenon; build_xbox ;;
    *)      die "usage: build.sh [wiiu|xenon|xbox|android|android-release|android-apk|clean|all]" ;;
esac
