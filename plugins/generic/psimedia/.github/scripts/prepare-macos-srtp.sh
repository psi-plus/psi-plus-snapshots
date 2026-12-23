#!/usr/bin/env bash
# Download the pinned SRTP source and matching OpenSSL target SDKs from Psi/QCA.
set -euo pipefail
lock=$1
deps=$2
mkdir -p "$deps"
deps=$(realpath "$deps")
srtp_repo=$(jq -er '.libsrtp.repository' "$lock")
srtp_ref=$(jq -er '.libsrtp.commit' "$lock")
[[ "$srtp_repo" == https://github.com/cisco/libsrtp.git && "$srtp_ref" =~ ^[0-9a-f]{40}$ ]]
git init -q "$deps/libsrtp"
git -C "$deps/libsrtp" fetch --depth 1 "$srtp_repo" "$srtp_ref"
test "$(git -C "$deps/libsrtp" rev-parse FETCH_HEAD)" = "$srtp_ref"
git -C "$deps/libsrtp" checkout --detach FETCH_HEAD
version=$(jq -er '.openssl.version' "$lock")
revision=$(jq -er '.openssl.revision' "$lock")
target=$(jq -er '.openssl.deployment_target' "$lock")
for arch in arm64 x86_64; do
    asset="openssl-$version-$revision-macos-$arch.tar.gz"
    archive="$deps/$asset"
    digest=$(jq -er --arg arch "$arch" '.openssl.sha256[$arch]' "$lock")
    [[ "$digest" =~ ^[0-9a-f]{64}$ ]]
    gh release download "deps-openssl-$version-$revision" --repo psi-im/qca -p "$asset" -O "$archive"
    printf '%s  %s\n' "$digest" "$archive" | sha256sum -c
    root="$deps/openssl-$arch"
    mkdir -p "$root"
    tar -xzf "$archive" -C "$root"
    grep -Fx "openssl=$version" "$root/openssl-bundle.txt"
    grep -Fx "arch=$arch" "$root/openssl-bundle.txt"
    grep -Fx "macos-deployment-target=$target" "$root/openssl-bundle.txt"
    grep -Fx "linkage=shared" "$root/openssl-bundle.txt"
done
