#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
root=$(pwd -P)
prior=${MONAD_DEPS:-$root/..}
image=${MONAD_IMAGE:-monad-2637:local}
mode=${1:-verify}

case "$mode" in
    verify) ;;
    benchmark)
        if [[ $(uname -s) != Linux || $(uname -m) != x86_64 ]] ||
            ! grep -qw avx2 /proc/cpuinfo; then
            printf 'Benchmark mode requires native x86-64 Linux with AVX2.\n' >&2
            exit 2
        fi
        ;;
    *) printf 'Usage: %s [verify|benchmark]\n' "$0" >&2; exit 2 ;;
esac

mkdir -p logs
prior=$(cd -- "$prior" && pwd -P)
work=${MONAD_WORK:-$(mktemp -d)}
work=$(cd -- "$work" && pwd -P)
printf 'Host %s\nDocker server %s\n' "$(uname -sm)"     "$(docker info --format '{{.OSType}}/{{.Architecture}}')" > logs/platform.log
if [[ "$mode" == benchmark ]] &&
    ! grep -Eq '^Docker server linux/(x86_64|amd64)$' logs/platform.log; then
    printf 'Benchmark mode requires a native amd64 Docker server.\n' >&2
    exit 2
fi

for dep in asmjit quill intx komihash cthash magic_enum unordered_dense evmc; do
    expected=$(git -C .. rev-parse "HEAD:third_party/$dep")
    actual=$(git -C "$prior/third_party/$dep" rev-parse HEAD)
    if [[ $expected != "$actual" || -n $(git -C "$prior/third_party/$dep" status --porcelain) ]]; then
        printf 'Dependency %s must be clean and at %s\n' "$dep" "$expected" >&2
        exit 1
    fi
    printf '%s %s\n' "$dep" "$expected"
done > logs/dependencies.log

base_args=(--rm --pull never --platform linux/amd64 --cpus 2
    --memory 2g --memory-swap 2g --network none
    --mount "type=bind,source=$root/..,target=/repo,readonly"
    --mount "type=bind,source=$root/verify,target=/verify,readonly"
    --mount "type=bind,source=$work,target=/work"
    --mount "type=bind,source=$root/logs,target=/logs"
    --mount "type=bind,source=$prior/third_party,target=/deps,readonly")
if [[ -n ${MONAD_CPUSET:-} ]]; then
    base_args+=(--cpuset-cpus "$MONAD_CPUSET")
fi
for phase in baseline alternate; do
    printf 'Building and checking %s; see logs/%s-build.log\n' "$phase" "$phase"
    docker run "${base_args[@]}" "$image" bash /verify/container.sh "$phase" \
        > "logs/$phase-platform.log" 2>&1
done

{
    for case_name in full-avx full-both; do
        cmp "logs/baseline-$case_name.asm.bin" "logs/alternate-$case_name.asm.bin"
        printf 'PASS %s: identical JIT allocation bytes\n' "$case_name"
    done
} > logs/fallback.log

if [[ "$mode" == benchmark ]]; then
    docker run "${base_args[@]}" "$image" bash /verify/benchmark.sh \
        | tee logs/native-benchmark.tsv
fi
