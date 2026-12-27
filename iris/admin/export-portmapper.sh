#!/usr/bin/env bash
# Export the exact gitlink from the requested revision, never a dirty working tree.
set -euo pipefail
ref=${1:?source revision}
out=${2:?destination}
root=$(git rev-parse --show-toplevel)
path=3rdparty/QNatPortMapper
sha=$(git -C "$root" ls-tree "$ref" -- "$path" | awk '$1 == "160000" { print $3 }')
[[ -n "$sha" ]] || exit 0 # Historical Iris tags predate the submodule.
if ! git -C "$root/$path" cat-file -e "$sha^{commit}" 2>/dev/null; then
    echo "Missing QNatPortMapper $sha. Initialize submodules for the requested revision." >&2
    exit 1
fi
mkdir -p "$out/$path"
git -C "$root/$path" archive "$sha" | tar -x -C "$out/$path"
test -f "$out/$path/natportmapper/natportmapper.cpp"
