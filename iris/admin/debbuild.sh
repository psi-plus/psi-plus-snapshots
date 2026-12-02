#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
set -euo pipefail
export LC_ALL=C

usage() {
    cat <<'EOF'
Usage: admin/debbuild.sh [options]
  --profile NAME     Native Debian/Ubuntu profile (default: detect OS)
  --source DIR       Iris source directory (default: script's repository)
  --build-dir DIR    Build directory (default: build-deb-<profile>)
  --output DIR       Package directory (default: <build-dir>/debs)
  --version VERSION  Override CMake's normal Iris version detection
  --jobs N           Parallel compiler jobs (default: nproc)
  --install-deps     Install build dependencies through apt (requires sudo)
  --stage DIR        Package an existing staging tree using build metadata
  --print-profile    Print the detected profile and exit
  -h, --help         Show this help

Builds native Qt6 packages against system QCA3; no source files are rewritten.
EOF
}
die() { echo "debbuild: $*" >&2; exit 1; }

source_dir=$(cd -- "$(dirname -- "$0")/.." && pwd)
profile="" build_dir="" output="" version="" stage="" jobs="" install_deps=0 print_profile=0
while (($#)); do
    case "$1" in
        --profile|--source|--build-dir|--output|--version|--jobs|--stage)
            (($# >= 2)) && [[ -n "$2" ]] || die "missing value for $1"
            case "$1" in
                --profile) profile=$2 ;;
                --source) source_dir=$2 ;;
                --build-dir) build_dir=$2 ;;
                --output) output=$2 ;;
                --version) version=$2 ;;
                --jobs) jobs=$2 ;;
                --stage) stage=$2 ;;
            esac
            shift 2 ;;
        --install-deps) install_deps=1; shift ;;
        --print-profile) print_profile=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) die "unknown argument: $1" ;;
    esac
done

# The packages are native to the build host, not cross-distribution packages.
[[ -r /etc/os-release ]] || die "cannot detect distribution"
. /etc/os-release
case "${ID:-}" in
    ubuntu|debian) ;;
    *) die "native Debian/Ubuntu environment required (found ${ID:-unknown})" ;;
esac
[[ "${VERSION_ID:-}" =~ ^[0-9]+(\.[0-9]+)*$ ]] || die "unknown distribution version"
detected_profile="$ID-$VERSION_ID"
[[ -z "$profile" || "$profile" == "$detected_profile" ]] ||
    die "profile $profile does not match host $detected_profile; use a container for other distributions"
profile=$detected_profile
if ((print_profile)); then
    printf '%s\n' "$profile"
    exit 0
fi

source_dir=$(realpath -e -- "$source_dir")
build_dir=$(realpath -m -- "${build_dir:-$source_dir/build-deb-$profile}")
output=$(realpath -m -- "${output:-$build_dir/debs}")
if [[ -n "$stage" ]]; then
    stage=$(realpath -e -- "$stage")
    [[ -d "$stage" ]] || die "stage is not a directory"
fi
[[ "$build_dir" != "$source_dir" ]] || die "an out-of-source build directory is required"
jobs=${jobs:-${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || die "invalid number of jobs: $jobs"
if [[ -n "$version" ]]; then
    version=${version#v}
    [[ "$version" =~ ^[0-9]+\.[0-9]+(\.[0-9]+){0,2}$ ]] || die "invalid Iris version: $version"
fi

if ((install_deps)); then
    sudo apt-get update
    sudo apt-get install -y build-essential git cmake ninja-build dpkg-dev \
        qt6-base-dev zlib1g-dev libusrsctp-dev libomemo-c-dev libqca3-qt6-dev
fi

echo "Building Iris packages for $profile"
mkdir -p "$build_dir"
# Staging, split package roots and dpkg-shlibdeps metadata are disposable.
# In particular, never create debian/control or debian/changelog in the repo.
work=$(mktemp -d "$build_dir/package.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
if [[ -z "$stage" ]]; then
    cmake -S "$source_dir" -B "$build_dir" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DIRIS_VERSION="$version" \
        -DUSE_QT6=ON -DBUILD_SHARED_LIBS=ON \
        -DIRIS_ENABLE_INSTALL=ON \
        -DIRIS_SYSTEM_QCA=3 -DIRIS_BUNDLED_QCA=OFF \
        -DIRIS_ENABLE_OMEMO=ON -DIRIS_BUNDLED_OMEMO_C=OFF \
        -DIRIS_BUNDLED_USRSCTP=OFF \
        -DIRIS_ENABLE_JDNS=ON -DIRIS_SYSTEM_JDNS=OFF
    cmake --build "$build_dir" --parallel "$jobs"
    stage="$work/stage"
    DESTDIR="$stage" cmake --install "$build_dir"
fi

built_version=$(cat "$build_dir/iris-version.txt")
[[ "$built_version" =~ ^[0-9]+\.[0-9]+(\.[0-9]+){0,2}$ ]] || die "invalid built version: $built_version"
[[ -z "$version" || "$version" == "$built_version" ]] || die "built version differs from requested version"
version=$built_version
qca_min_version=$(cat "$build_dir/iris-qca-min-version.txt")
[[ "$qca_min_version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "invalid minimum QCA version"
arch=$(dpkg --print-architecture)
[[ -n "$(find "$stage" -type f -name "libiris-qt6.so.$version" -print -quit)" ]] ||
    die "staging tree does not contain libiris-qt6.so.$version"

cd "$work"
mkdir -p runtime dev debian packages
while IFS= read -r -d '' f; do
    rel=${f#"$stage"/}
    case "$rel" in
        usr/include/*|*/cmake/*|*/pkgconfig/*|*/libiris-qt6.so) dst=dev ;;
        *) dst=runtime ;;
    esac
    mkdir -p "$dst/$(dirname "$rel")"
    cp -a "$f" "$dst/$rel"
done < <(find "$stage" \( -type f -o -type l \) -print0)

make_deb() {
    local dir=$1 pkg=$2 depends=$3 desc=$4
    mkdir -p "$dir/DEBIAN"
    cat > "$dir/DEBIAN/control" <<CTRL
Package: $pkg
Version: $version
Architecture: $arch
Maintainer: Psi IM developers
Depends: $depends
Section: libs
Priority: optional
Description: $desc
CTRL
    dpkg-deb --build --root-owner-group "$dir" "packages/${pkg}_${version}_${arch}.deb"
}

# Preserve the runtime minimum rather than pinning the exact QCA build.
cat > debian/control <<'CTRL'
Source: iris
Section: libs
Priority: optional
Maintainer: Psi IM developers
Standards-Version: 4.6.2

Package: libiris-qt6-1
Architecture: any
Depends: ${shlibs:Depends}
Description: Iris Qt6 XMPP runtime library
 Iris Qt6 XMPP runtime library
CTRL
printf 'libqca3-qt6 3 libqca3-qt6-3 (>= %s)\n' "$qca_min_version" > debian/shlibs.local
runtime_so=$(find runtime -type f -name "libiris-qt6.so.$version" -print -quit)
runtime_depends=$(dpkg-shlibdeps --ignore-missing-info -O "$runtime_so" | sed -n 's/^shlibs:Depends=//p')
[[ -n "$runtime_depends" ]] || die "could not determine runtime dependencies"
make_deb runtime libiris-qt6-1 "$runtime_depends" 'Iris Qt6 XMPP runtime library'
make_deb dev libiris-qt6-dev \
    "libiris-qt6-1 (= $version), libqca3-qt6-dev (>= $qca_min_version), qt6-base-dev, libusrsctp-dev" \
    'Iris Qt6 XMPP development files'

mkdir -p "$output"
for deb in packages/*.deb; do
    [[ "$(dpkg-deb -f "$deb" Version)" == "$version" ]] || die "package version mismatch: $deb"
done
for deb in packages/*.deb; do
    mv -f -- "$deb" "$output/"
    printf '%s/%s\n' "$output" "${deb##*/}"
done
