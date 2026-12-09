#!/usr/bin/env bash
# Compare both builds on one runner. Keep the old consumer binary unchanged.
set -euo pipefail
reference=${1:-v3.4.1}
work=$(realpath -m "${2:?Specify a working directory}")
root=$(git rev-parse --show-toplevel)
harness="$root/unittest/cmake/release-comparison"
mkdir -p "$work/reports"
git worktree add --detach "$work/reference" "$reference"
trap 'git worktree remove --force "$work/reference"' EXIT

build() {
    local label=$1 source=$2
    cmake -S "$source" -B "$work/$label-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_WITH_QT6=ON \
        -DBUILD_SHARED_LIBS=ON -DQCA_SUFFIX=qt6 \
        -DQCA_INSTALL_IN_QT_PREFIX=OFF -DUSE_RELATIVE_PATHS=ON \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$work/$label-sdk" \
        '-DBUILD_PLUGINS=ossl;botan' -DBUILD_TESTS=OFF -DBUILD_TOOLS=OFF
    cmake --build "$work/$label-build" --parallel 2
    cmake --install "$work/$label-build"
    cmake -S "$harness" -B "$work/$label-consumer" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        "-DQca3-qt6_DIR=$work/$label-sdk/lib/cmake/Qca3-qt6"
    cmake --build "$work/$label-consumer"
}

build reference "$work/reference"
build candidate "$root"
for label in reference candidate; do
    sdk="$work/$label-sdk"
    lib="$sdk/lib/libqca3-qt6.so.3"
    readelf -d "$lib" | grep SONAME > "$work/reports/$label-soname.txt"
    nm -D --defined-only --format=posix "$lib" | awk '{print $1}' | sort -u > "$work/reports/$label-symbols.txt"
    LD_LIBRARY_PATH="$sdk/lib" "$work/$label-consumer/release-comparison" --layout > "$work/reports/$label-layout.txt"
    git -C "$([[ "$label" == reference ]] && echo "$work/reference" || echo "$root")" rev-parse HEAD > "$work/reports/$label-commit.txt"
done
diff -u "$work/reports/reference-soname.txt" "$work/reports/candidate-soname.txt"
diff -u "$work/reports/reference-layout.txt" "$work/reports/candidate-layout.txt"
comm -23 "$work/reports/reference-symbols.txt" "$work/reports/candidate-symbols.txt" | c++filt > "$work/reports/removed-symbols.txt"
# Private implementation types and internal exports may change. Preserve
# the full report for review instead of treating all differences as ABI breaks.
abidiff "$work/reference-sdk/lib/libqca3-qt6.so.3" "$work/candidate-sdk/lib/libqca3-qt6.so.3" \
    > "$work/reports/abidiff.txt" || {
        rc=$?
        if (( rc & 3 )); then exit "$rc"; fi
    }
for label in reference candidate; do
    sdk="$work/$label-sdk"
    consumer="$work/reference-consumer/release-comparison"
    export LD_LIBRARY_PATH="$sdk/lib"
    export QCA_PLUGIN_PATH="$sdk/lib/qca3-qt6"
    ldd "$consumer" | tee "$work/reports/$label-ldd.txt"
    grep -F "$sdk/lib/libqca3-qt6.so.3" "$work/reports/$label-ldd.txt"
    "$consumer" | tee "$work/reports/$label-benchmark.csv"
done
python3 - "$work/reports" <<'PY'
import csv
import pathlib
import sys
path = pathlib.Path(sys.argv[1])
def read(label):
    with (path / (label + "-benchmark.csv")).open() as f:
        return {(r["provider"], r["operation"], r["size"]): float(r["ns_per_request"])
                for r in csv.DictReader(f)}
old, new = read("reference"), read("candidate")
with (path / "comparison.txt").open("w") as f:
    for key in sorted(old.keys() | new.keys()):
        if key in old and key in new:
            print(*key, f"{old[key]:.2f} -> {new[key]:.2f} ns", f"{old[key]/new[key]:.2f}x", file=f)
        else:
            print(*key, "not supported by both builds", file=f)
print((path / "comparison.txt").read_text())
PY
