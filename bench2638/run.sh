#!/usr/bin/env bash
set -euo pipefail
bench=$(cd -- "$(dirname -- "$0")" && pwd -P)
default_repo=$bench/..
if [[ -d "$default_repo/repo/category/vm" ]]; then
    default_repo=$default_repo/repo
fi
repo=$(cd -- "${MONAD_REPO:-$default_repo}" && pwd -P)
deps=$(cd -- "${MONAD_DEPS:-$repo}" && pwd -P)
image=${MONAD_IMAGE:-monad-1636-verify:local}
mode=${1:-verify}
base=17f6513dd45d462c9bb66a1df1cba72711030214

case "$mode" in
    verify) ;;
    benchmark)
        if [[ $(uname -s) != Linux || $(uname -m) != x86_64 ]] ||
            ! grep -qw avx2 /proc/cpuinfo ||
            ! grep -Eq '^linux/(x86_64|amd64)$'                 <<< "$(docker info --format '{{.OSType}}/{{.Architecture}}')"; then
            printf 'Benchmark mode requires an x86-64 Linux host and Docker server with AVX2.\n' >&2
            exit 2
        fi
        ;;
    *) printf 'Usage: %s [verify|benchmark]\n' "$0" >&2; exit 2 ;;
esac
if [[ $(git -C "$repo" rev-parse HEAD) != "$base" ]]; then
    printf 'Expected Monad checkout at %s\n' "$base" >&2
    exit 2
fi

out=${MONAD_OUT:-$(mktemp -d "$(dirname -- "$repo")/monad-2638-XXXXXX")}
mkdir -p -- "$out"
out=$(cd -- "$out" && pwd -P)
if [[ "$out/" == "$repo/"* || -n $(ls -A -- "$out") ]]; then
    printf 'MONAD_OUT must be an empty directory outside the checkout.\n' >&2
    exit 2
fi
mkdir -p "$out/logs" "$out/upstream" "$out/alternate"
printf 'Outputs in %s\n' "$out"
printf 'Commit %s\nHost %s\nDocker server %s\n' "$base" "$(uname -sm)"     "$(docker info --format '{{.OSType}}/{{.Architecture}}')" > "$out/logs/host.log"

for dep in asmjit quill intx komihash cthash magic_enum unordered_dense evmc; do
    expected=$(git -C "$repo" rev-parse "$base:third_party/$dep")
    actual=$(git -C "$deps/third_party/$dep" rev-parse HEAD)
    if [[ "$expected" != "$actual" ||
          -n $(git --no-optional-locks -C "$deps/third_party/$dep" status --porcelain) ]]; then
        printf 'Dependency %s must be clean and at %s.\n' "$dep" "$expected" >&2
        exit 1
    fi
    printf '%s %s\n' "$dep" "$expected"
done > "$out/logs/dependencies.log"

for source_file in category/vm/compiler/ir/x86/emitter.cpp test/vm/unit/emitter_tests.cpp; do
    mkdir -p "$out/alternate/$(dirname -- "$source_file")"
    git -C "$repo" show "$base:$source_file" > "$out/upstream/${source_file##*/}"
    cp "$out/upstream/${source_file##*/}" "$out/alternate/$source_file"
done
git -C "$out/alternate" apply "$bench/shift.patch" "$bench/regression.patch"

args=(--rm --pull never --name "monad-2638-$$-$RANDOM" --platform linux/amd64
    --cpus 2 --memory 2g --memory-swap 2g --network none
    --mount "type=bind,source=$repo,target=/repo,readonly"
    --mount "type=bind,source=$bench,target=/bench,readonly"
    --mount "type=bind,source=$deps/third_party,target=/deps,readonly"
    --mount "type=bind,source=$out,target=/work")
if [[ -n ${MONAD_CPUSET:-} ]]; then
    args+=(--cpuset-cpus "$MONAD_CPUSET")
fi
docker run "${args[@]}" "$image" bash /bench/build.sh "$mode"     2>&1 | tee "$out/logs/container.log"
