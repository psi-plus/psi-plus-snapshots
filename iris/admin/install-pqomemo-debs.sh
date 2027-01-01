#!/usr/bin/env bash
# Install the reviewed binaries only. No Cargo checkout or Rust toolchain.
set -euo pipefail
case "${1:?distribution required}" in
    ubuntu-24.04|debian-13) suffix=ubuntu24.04.1 ;;
    ubuntu-26.04) suffix=ubuntu26.04.1 ;;
    *) exit 2 ;;
esac
[[ $(dpkg --print-architecture) == amd64 ]]
lock=dependencies.lock.json
tag=$(jq -er .pqomemo.tag "$lock")
commit=$(jq -er .pqomemo.commit "$lock")
[[ $tag =~ ^v0\.[0-9]+\.[0-9]+$ && $commit =~ ^[a-f0-9]{40}$ ]]
repo=psi-im/pqomemo
test "$(gh api "repos/$repo/commits/$tag" --jq .sha)" = "$commit"
out="${RUNNER_TEMP:?}/pqomemo-debs"
mkdir "$out"
files=()
for package in libpqomemo0 libpqomemo-dev; do
    file="${package}_${tag#v}-1-${suffix}_amd64.deb"
    digest=$(jq -er --arg file "$file" '.pqomemo.sha256[$file]' "$lock")
    [[ $digest =~ ^[a-f0-9]{64}$ ]]
    gh release download "$tag" --repo "$repo" --pattern "$file" --output "$out/$file"
    echo "$digest  $out/$file" | sha256sum --check
    test "$(dpkg-deb -f "$out/$file" Package)" = "$package"
    test "$(dpkg-deb -f "$out/$file" Version)" = "${tag#v}-1~${suffix}"
    files+=("$out/$file")
done
sudo apt-get install -y "${files[@]}"
