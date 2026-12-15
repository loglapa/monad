#!/usr/bin/env bash
set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
src=$(realpath -- "${1:-$here/..}")
out=$(realpath -m -- "${2:-/out}")
intx=$(realpath -m -- "${3:-$src/third_party/intx}")
header=category/core/runtime/uint256.hpp
timing=${TIMING:-0}
repeats=${REPEATS:-5}
rounds=${ROUNDS:-2048}

if [[ $(uname -m) != x86_64 || $(uname -s) != Linux ]]; then
    echo 'Run in a linux/amd64 container.' >&2
    exit 1
fi
if [[ $timing != 0 && $timing != 1 ]]; then
    echo 'TIMING must be 0 or 1.' >&2
    exit 1
fi
if [[ $timing == 1 ]]; then
    if ! grep -Eq '^vendor_id\s*: (GenuineIntel|AuthenticAMD|HygonGenuine)$' /proc/cpuinfo ||
        grep -Eqi 'qemu|virtualapple|rosetta|tcg' /proc/cpuinfo; then
        echo 'Timing requires a native x86-64 host and a non-emulated container.' >&2
        exit 1
    fi
    if [[ ! $repeats =~ ^[1-9][0-9]*$ || ! $rounds =~ ^[1-9][0-9]*$ ]]; then
        echo 'REPEATS and ROUNDS must be positive decimal integers.' >&2
        exit 1
    fi
fi
if [[ ! -f $src/$header || ! -f $intx/include/intx/intx.hpp ]]; then
    echo 'Pass the Monad root, output directory, and checked-out intx root.' >&2
    exit 1
fi
if [[ $out == "$src" || $out == "$src/"* ]]; then
    echo 'Choose an output directory outside the source checkout.' >&2
    exit 1
fi

mkdir -p -- "$out"
# Always keep an entire matrix together, even if a previous run failed.
run=$(mktemp -d "$out/run.XXXXXXXX")
exec > >(tee "$run/run.log") 2>&1
echo "Artifacts: $run"
export LC_ALL=C
export GIT_OPTIONAL_LOCKS=0
# Read repository metadata when available. The source hashes also cover
# checkouts mounted without their Git metadata or with different ownership.
{
    if command -v git >/dev/null; then
        echo 'Monad revision and tracked intx:'
        if git -C "$src" rev-parse HEAD; then
            git -C "$src" ls-tree HEAD third_party/intx
        fi
        echo 'intx revision (may be unavailable with a standalone bind mount):'
        git -C "$intx" rev-parse --show-prefix HEAD || true
    fi
    sha256sum "$src/$header" "$intx/include/intx/intx.hpp"
    g++-15 --version
    clang++-19 --version
    objdump --version | head -1
    uname -a
    grep -m 1 '^model name' /proc/cpuinfo
    grep -m 1 '^flags' /proc/cpuinfo
    for limit in cpu.max memory.max; do
        if [[ -r /sys/fs/cgroup/$limit ]]; then
            printf '%s ' "$limit"
            cat "/sys/fs/cgroup/$limit"
        fi
    done
    printf 'TIMING=%s REPEATS=%s ROUNDS=%s\n' "$timing" "$repeats" "$rounds"
} | tee "$run/environment.txt"

overlay=$run/macro-off
mkdir -p "$overlay/$(dirname "$header")"
python3 - "$src/$header" "$overlay/$header" <<'PY'
import pathlib
import sys

source, target = map(pathlib.Path, sys.argv[1:])
original = source.read_bytes()
definition = b'#define MONAD_NO_VECTORIZE __attribute__((optimize("no-tree-vectorize")))'
if original.count(definition) != 1:
    raise SystemExit("Expected exactly one current GCC macro definition in uint256.hpp")
target.write_bytes(original.replace(definition, b'#define MONAD_NO_VECTORIZE'))
PY
diff -u --label upstream --label macro-off "$src/$header" "$overlay/$header" > "$run/macro-off.diff" ||
    [[ $? == 1 ]]

# Match the code-generation flags of a hardened Haswell CMake Release build.
release=(-std=gnu++26 -O3 -DNDEBUG -march=haswell -D_GNU_SOURCE
    -D_GLIBCXX_ASSERTIONS -fsanitize=bounds -fsanitize-trap=bounds
    -fstrict-flex-arrays=3 -ftrivial-auto-var-init=zero)
gcc_lib=$(dirname "$(g++-15 -print-libgcc-file-name)")
variants=(macro-on macro-off no-loop no-slp no-vector)
binaries=()

set -x
for family in gcc clang; do
    if [[ $family == gcc ]]; then
        cxx=(g++-15)
        loop=-fno-tree-loop-vectorize
        slp=-fno-tree-slp-vectorize
        reports=(-fopt-info-vec-all)
    else
        cxx=(clang++-19 -stdlib=libstdc++ "--gcc-install-dir=$gcc_lib")
        loop=-fno-vectorize
        slp=-fno-slp-vectorize
        reports=(-Rpass=loop-vectorize -Rpass=slp-vectorizer
            -Rpass-missed=loop-vectorize -Rpass-missed=slp-vectorizer)
    fi
    "${cxx[@]}" "${release[@]}" -I"$src" -isystem "$intx/include" \
        -c "$here/driver.cpp" -o "$run/$family-driver.o"

    for variant in "${variants[@]}"; do
        dir=$run/$family-$variant
        mkdir "$dir"
        flags=()
        if [[ $variant != macro-on ]]; then
            flags+=(-I"$overlay" -DBENCH_MACRO_OFF)
        fi
        case $variant in
            no-loop) flags+=("$loop") ;;
            no-slp) flags+=("$slp") ;;
            no-vector) flags+=("$loop" "$slp") ;;
        esac
        "${cxx[@]}" "${release[@]}" "${flags[@]}" -I"$src" -ffunction-sections \
            "${reports[@]}" -c "$here/kernels.cpp" -o "$dir/kernels.o" \
            2> "$dir/vectorizer.log" || { cat "$dir/vectorizer.log"; exit 1; }
        objdump -drw -Mintel "$dir/kernels.o" > "$dir/kernels.asm"
        "${cxx[@]}" "$run/$family-driver.o" "$dir/kernels.o" -o "$dir/bench"
        "$dir/bench" --check | tee "$dir/check.txt"
        binaries+=("$dir/bench")
    done
done
set +x

python3 "$here/assembly.py" "$run"
if [[ $timing == 1 ]]; then
    results=$run/timings.csv
    echo 'repeat,variant,kernel,divisor_bits,operations,ns_per_op,checksum' > "$results"
    # Rotate the starting variant each repeat to spread startup and drift effects.
    for ((repeat = 0; repeat < repeats; ++repeat)); do
        for ((i = 0; i < ${#binaries[@]}; ++i)); do
            binary=${binaries[(i + repeat) % ${#binaries[@]}]}
            variant=$(basename "$(dirname "$binary")")
            "$binary" --time "$rounds" | sed "s/^/$((repeat + 1)),$variant,/" >> "$results"
        done
    done
    python3 - "$results" <<'PY' > "$run/medians.csv"
import csv
import statistics
import sys
from collections import defaultdict

groups = defaultdict(list)
checksums = defaultdict(set)
with open(sys.argv[1]) as rows:
    for row in csv.DictReader(rows):
        key = row["kernel"], row["divisor_bits"]
        groups[(row["variant"], *key)].append(float(row["ns_per_op"]))
        checksums[key].add(row["checksum"])
if any(len(values) != 1 for values in checksums.values()):
    raise SystemExit("Timed checksums differ across variants or repeats")
writer = csv.writer(sys.stdout)
writer.writerow(("variant", "kernel", "divisor_bits", "samples", "median_ns_per_op"))
for key, samples in sorted(groups.items()):
    writer.writerow((*key, len(samples), statistics.median(samples)))
PY
    cat "$results"
    echo "Timing samples and medians: $results $run/medians.csv"
fi
echo "Finished: $run"
