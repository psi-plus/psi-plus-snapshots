#!/usr/bin/env bash
# Build the missing Ubuntu Noble GStreamer AEC plugin against the distro ABI.
set -euo pipefail
export LC_ALL=C
repo=$(cd "$(dirname "$0")/../.." && pwd)
lock="$repo/ci/linux/gstreamer-extra.lock.json"
out=$(realpath -m "${1:?output directory required}")
source /etc/os-release
[[ "$ID" == ubuntu && "$VERSION_ID" == 24.04 && "$(uname -m)" == x86_64 ]]
gst_version=$(jq -er .gstreamer.version "$lock")
gst_commit=$(jq -er .gstreamer.commit "$lock")
apm_version=$(jq -er .webrtc_audio_processing.version "$lock")
apm_url=$(jq -er .webrtc_audio_processing.url "$lock")
apm_sha=$(jq -er .webrtc_audio_processing.sha256 "$lock")
for module in gstreamer-1.0 gstreamer-base-1.0 gstreamer-audio-1.0 gstreamer-bad-audio-1.0; do
    test "$(pkg-config --modversion "$module")" = "$gst_version"
done
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p "$out" sdk/lib/gstreamer-1.0 sdk/licenses sources
# APM is a separate upstream release; verify the published checksum before extraction.
curl --fail --location --retry 3 "$apm_url" -o sources/webrtc-audio-processing.tar.xz
printf '%s  %s\n' "$apm_sha" sources/webrtc-audio-processing.tar.xz | sha256sum --check -
tar -xf sources/webrtc-audio-processing.tar.xz
apm_src="$work/webrtc-audio-processing-$apm_version"
meson setup apm-build "$apm_src" --prefix "$work/apm" --libdir lib \
    --buildtype release --default-library shared --wrap-mode nodownload
meson compile -C apm-build -j 4
meson install -C apm-build
export PKG_CONFIG_PATH="$work/apm/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
test "$(pkg-config --modversion webrtc-audio-processing-1)" = "$apm_version"

# Only the three upstream C++ translation units are needed. Link against the
# already installed GStreamer libraries, not a second copy of GStreamer.
git init -q gst
git -C gst remote add origin "$(jq -er .gstreamer.repository "$lock")"
git -C gst fetch --depth 1 --filter=blob:none origin "$gst_commit"
test "$(git -C gst rev-parse FETCH_HEAD)" = "$gst_commit"
gst_dir=subprojects/gst-plugins-bad
plugin_dir="$gst_dir/ext/webrtcdsp"
git -C gst archive "$gst_commit" "$plugin_dir" "$gst_dir/COPYING" | tar -xf -
plugin="$work/sdk/lib/gstreamer-1.0/libgstwebrtcdsp.so"
read -r -a flags <<< "$(pkg-config --cflags --libs \
    gstreamer-base-1.0 gstreamer-audio-1.0 gstreamer-bad-audio-1.0 webrtc-audio-processing-1)"
g++ -std=c++17 -O2 -fPIC -shared -Wl,-z,defs \
    "-DVERSION=\"$gst_version\"" '-DPACKAGE="gst-plugins-bad"' \
    '-DGST_PACKAGE_NAME="GStreamer Bad Plug-ins (PsiMedia AEC SDK)"' \
    '-DGST_PACKAGE_ORIGIN="https://gstreamer.freedesktop.org/"' \
    "$plugin_dir/gstwebrtcdsp.cpp" "$plugin_dir/gstwebrtcechoprobe.cpp" \
    "$plugin_dir/gstwebrtcdspplugin.cpp" "${flags[@]}" \
    -Wl,-rpath,'$ORIGIN/..' -o "$plugin"

# Include the actual APM/Abseil ELF closure, not any system GStreamer/GLib
# libraries. Flatten SONAME symlinks so consumers can copy them safely.
deps=$(LD_LIBRARY_PATH="$work/apm/lib" ldd "$plugin")
printf '%s\n' "$deps"
if grep -q 'not found' <<< "$deps"; then exit 1; fi
while read -r name path; do
    install -m 755 "$(realpath "$path")" "sdk/lib/$name"
    patchelf --set-rpath '$ORIGIN' "sdk/lib/$name"
done < <(awk '$1 ~ /^lib(webrtc_audio_processing|webrtc-audio-processing|absl_)/ && $2 == "=>" {print $1, $3}' <<< "$deps")
compgen -G 'sdk/lib/libwebrtc*so*' >/dev/null
cp "$gst_dir/COPYING" sdk/licenses/gstreamer-LGPL.txt
for name in COPYING LICENSE PATENTS AUTHORS; do
    if [[ -f "$apm_src/$name" ]]; then cp "$apm_src/$name" "sdk/licenses/webrtc-$name"; fi
done
test -f sdk/licenses/webrtc-COPYING || test -f sdk/licenses/webrtc-LICENSE
cp /usr/share/doc/libabsl-dev/copyright sdk/licenses/abseil-copyright

# Verify the staged runtime, with a new registry and no build-prefix libraries.
export LD_LIBRARY_PATH="$work/sdk/lib"
export GST_PLUGIN_PATH_1_0="$work/sdk/lib/gstreamer-1.0"
export GST_PLUGIN_PATH="$GST_PLUGIN_PATH_1_0"
export GST_REGISTRY="$work/sdk-registry.bin"
unset GST_PLUGIN_SYSTEM_PATH GST_PLUGIN_SYSTEM_PATH_1_0
for element in webrtcdsp webrtcechoprobe; do
    info=$(timeout 30s gst-inspect-1.0 "$element")
    test "$(awk '$1 == "Filename" {print $2; exit}' <<< "$info")" = "$plugin"
done
deps=$(ldd "$plugin")
printf '%s\n' "$deps"
if grep -q 'not found' <<< "$deps"; then exit 1; fi
while read -r path; do
    [[ "$path" == "$work/sdk/lib/"* ]]
done < <(awk '$1 ~ /^lib(webrtc_audio_processing|webrtc-audio-processing|absl_)/ && $2 == "=>" {print $3}' <<< "$deps")
# Use the actual echo reference element and enable AEC in a bounded pipeline.
timeout 45s gst-launch-1.0 -q audiotestsrc num-buffers=100 samplesperbuffer=480 \
    ! audio/x-raw,format=S16LE,rate=48000,channels=1 \
    ! webrtcechoprobe name=reference \
    ! webrtcdsp probe=reference echo-cancel=true ! fakesink

dpkg-query -W -f='${binary:Package}=${Version}\n' 'libabsl*' 'libgstreamer*' > sdk/build-packages.txt
jq --arg sha "$(git -C "$repo" rev-parse HEAD)" \
    '. + {psimedia_source_commit: $sha}' "$lock" > sdk/manifest.json
(cd sdk; find lib licenses -type f -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS)
asset=gstreamer-extra-ubuntu-24.04-x86_64
tar -C sdk -cJf "$out/$asset.tar.xz" .
# Corresponding source and build instructions accompany the LGPL plugin.
cp -a "$gst_dir" sources/gst-plugins-bad
cp "$repo/ci/linux/build-gstreamer-extra.sh" "$lock" sources/
tar -C sources -cJf "$out/$asset-sources.tar.xz" .
(cd "$out"; sha256sum "$asset.tar.xz" "$asset-sources.tar.xz" > SHA256SUMS.txt)
