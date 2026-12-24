#!/usr/bin/env bash
# Run inside the shared Linux-host/macOS-target Qt image.
set -euo pipefail
arch=$1
target=$2
gst_version=$3
srtp_version=$4
driver=/opt/ci-toolkit/osxcross
gst=/Library/Frameworks/GStreamer.framework/Versions/1.0
openssl="/deps/openssl-$arch"
srtp="/work/srtp-$arch"
output="/work/sdk-$arch"
# Use the Linux tool even when CMAKE_PREFIX_PATH includes the macOS SDK.
# Its pkg-config executable is Mach-O and cannot run in this container.
host_pkg_config=/usr/bin/pkg-config
export PKG_CONFIG_LIBDIR="$gst/lib/pkgconfig"
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR
test "$("$host_pkg_config" --modversion gstreamer-1.0)" = "$gst_version"
"$host_pkg_config" --exists glib-2.0 gobject-2.0 gthread-2.0 gstreamer-app-1.0 \
    gstreamer-base-1.0 gstreamer-audio-1.0 gstreamer-video-1.0 gstreamer-rtp-1.0
lipo "$gst/lib/libgstreamer-1.0.0.dylib" -verify_arch "$arch"
lipo "$openssl/lib/libcrypto.3.dylib" -verify_arch "$arch"
# Build the same OpenSSL-backed SRTP version as Psi's DMG.
OSXCROSS_EXTRA_ROOTS="$openssl" OSXCROSS_SOURCE_DIR=/deps/libsrtp \
    OSXCROSS_BUILD_DIR="/work/build-srtp-$arch" \
    bash "$driver/configure.sh" "$arch" "$target" \
    -DCMAKE_INSTALL_PREFIX="$srtp" -DCMAKE_INSTALL_NAME_DIR=@rpath \
    -DOPENSSL_ROOT_DIR="$openssl" -DOPENSSL_USE_STATIC_LIBS=OFF \
    -DOPENSSL_CRYPTO_LIBRARY="$openssl/lib/libcrypto.3.dylib" \
    -DOPENSSL_SSL_LIBRARY="$openssl/lib/libssl.3.dylib" -DOPENSSL_INCLUDE_DIR="$openssl/include" \
    -DBUILD_SHARED_LIBS=ON -DENABLE_OPENSSL=ON -DENABLE_NSS=OFF \
    -DENABLE_MBEDTLS=OFF -DLIBSRTP_TEST_APPS=OFF
cmake --build "/work/build-srtp-$arch" --parallel 4
cmake --install "/work/build-srtp-$arch"
test -f "$srtp/include/srtp2/srtp.h"
test -f "$srtp/lib/libsrtp2.$srtp_version.dylib"
otool -L "$srtp/lib/libsrtp2.$srtp_version.dylib" | grep -F libcrypto.3.dylib
OSXCROSS_EXTRA_ROOTS="$gst;$srtp;$openssl" OSXCROSS_SOURCE_DIR=/src \
    OSXCROSS_BUILD_DIR="/work/build-plugin-$arch" \
    bash "$driver/configure.sh" "$arch" "$target" \
    -DCMAKE_INSTALL_PREFIX="$output" -DCMAKE_INSTALL_NAME_DIR=@rpath \
    -DPKG_CONFIG_EXECUTABLE="$host_pkg_config" -DPKG_CONFIG_USE_CMAKE_PREFIX_PATH=FALSE \
    -DQT_DEFAULT_MAJOR_VERSION=6 -DBUILD_DEMO=OFF -DBUILD_PSIPLUGIN=ON \
    -DPSIMEDIA_BUILD_TESTS=OFF -DPSIMEDIA_BUILD_SCREENCAPTUREKIT_TESTS=ON -DPSIMEDIA_ENABLE_SRTP=ON \
    -DSRTP_ROOT="$srtp" -DPSIMEDIA_SRTP_LIBRARY="$srtp/lib/libsrtp2.dylib" \
    -DPSIMEDIA_SRTP_INCLUDE_DIR="$srtp/include" -DPLUGINS_ROOT_DIR=/src/_psi/plugins
cmake --build "/work/build-plugin-$arch" --parallel 4
cmake --install "/work/build-plugin-$arch"
plugin=$(find "$output" -type f -name '*mediaplugin*.dylib' -print -quit)
test -s "$plugin"
python3 "$driver/macos_macho.py" "$arch" "$target" "$plugin" "$srtp/lib/libsrtp2.$srtp_version.dylib"
lipo -archs "$plugin" | grep -Fx "$arch"
otool -L "$plugin" | tee "$output/mediaplugin-dependencies.txt"
grep -F libsrtp2 "$output/mediaplugin-dependencies.txt"
grep -F libgstreamer-1.0 "$output/mediaplugin-dependencies.txt"
# Prevent host paths from leaking into the plugin's dynamic dependency names.
# otool -L prints the inspected file's absolute path as a non-indented header.
# Only the indented dependency entries are load commands.
if grep -E '^[[:space:]]+(/work/|/deps/|/src/|/opt/qt-target/|/usr/lib/x86_64-linux-gnu/)' "$output/mediaplugin-dependencies.txt"; then
    echo "Non-portable cross-build path in plugin dependencies" >&2
    exit 1
fi
mkdir -p "$output/share/licenses/psimedia"
cp /src/COPYING "$output/share/licenses/psimedia/COPYING"
