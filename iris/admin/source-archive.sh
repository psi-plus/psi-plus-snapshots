#!/usr/bin/env bash
set -euo pipefail
ref=${1:?source revision}
version=${2:?version without v}
out=${3:?output directory}
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+([.-][A-Za-z0-9.-]+)?$ ]]
root=$(git rev-parse --show-toplevel)
sha=$(git rev-parse --verify "$ref^{commit}")
epoch=$(git show -s --format=%ct "$sha")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
name="iris-$version"
mkdir -p "$work/$name" "$out"
git archive "$sha" | tar -x -C "$work/$name"
bash "$root/admin/export-portmapper.sh" "$sha" "$work/$name"
printf '%s\n' "$version" > "$work/$name/.version"
tar -C "$work" --sort=name --mtime="@$epoch" --owner=0 --group=0 --numeric-owner \
    -cJf "$out/$name.tar.xz" "$name"
