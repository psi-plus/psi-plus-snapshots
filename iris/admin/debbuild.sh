#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
set -euo pipefail
source_dir=$(cd "$(dirname "$0")/.." && pwd)
output="" build_dir="" version="" profile="" jobs=""
install_deps=0
while (($#)); do
    case "$1" in
        --source|--output|--build-dir|--version|--profile|--jobs)
            (($# >= 2)) || exit 2
            case "$1" in
                --source) source_dir=$2 ;;
                --output) output=$2 ;;
                --build-dir) build_dir=$2 ;;
                --version) version=$2 ;;
                --profile) profile=$2 ;;
                --jobs) jobs=$2 ;;
            esac
            shift 2 ;;
        --install-deps) install_deps=1; shift ;;
        --print-profile) . /etc/os-release; echo "$ID-$VERSION_ID"; exit ;;
        --help|-h)
            echo "Usage: admin/debbuild.sh [--source DIR] [--profile NAME] [--version VERSION] [--jobs N] [--build-dir DIR] [--output DIR] [--install-deps]"
            echo "Builds committed sources using debhelper; no checkout files are modified."
            exit ;;
        *) echo "Unsupported option: $1" >&2; exit 2 ;;
    esac
done
. /etc/os-release
[[ "$ID" == ubuntu || "$ID" == debian ]]
[[ -z "$profile" || "$profile" == "$ID-$VERSION_ID" ]]
source_dir=$(realpath "$source_dir")
output=$(realpath -m "${output:-${build_dir:-$source_dir/build-deb-$ID-$VERSION_ID}/debs}")
if ((install_deps)); then
    sudo apt-get update
    sudo apt-get install -y build-essential git debhelper cmake ninja-build dpkg-dev pkgconf python3 \
        qt6-base-dev zlib1g-dev libusrsctp-dev libomemo-c-dev libqca3-qt6-dev libqjdns-qt6-dev
fi
if [[ -n "$jobs" ]]; then
    [[ "$jobs" =~ ^[1-9][0-9]*$ ]]
    export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:-} parallel=$jobs"
fi
export IRIS_DEB_VERSION="$version"
helper=$(cd "$(dirname "$0")/../debian" && pwd)/build-deb
cd "$source_dir"
exec "$helper" HEAD "$output"
