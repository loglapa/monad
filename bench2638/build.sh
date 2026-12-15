#!/usr/bin/env bash
set -euo pipefail
mode=$1
export CC=gcc-15 CXX=g++-15
src=/work/src
build=/work/build
logs=/work/logs
emitter=category/vm/compiler/ir/x86/emitter.cpp
regression=Emitter.shift_stack_offset_uses_spill_origin
shift_tests='Emitter.shl*:Emitter.shr*:Emitter.sar*:Emitter.shift_*'
uname -m
g++-15 --version
sed -n '/^model name/p; /^flags/{p;q;}' /proc/cpuinfo
if [[ "$mode" == benchmark ]]; then
    grep -qw avx2 /proc/cpuinfo
fi
mkdir -p "$src/category" "$src/third_party" "$src/test/vm"
cp -R /repo/category/{core,crypto,vm} "$src/category/"
cp -R /repo/cmake "$src/"
cp -R /repo/test/vm/{unit,utils} "$src/test/vm/"
cp -R /repo/third_party/openssl "$src/third_party/"
for dep in asmjit quill intx komihash cthash magic_enum unordered_dense evmc; do
    ln -s "/deps/$dep" "$src/third_party/$dep"
done
cp /work/upstream/emitter.cpp "$src/$emitter"
cp /work/alternate/test/vm/unit/emitter_tests.cpp "$src/test/vm/unit/"
clang-format-19 --style=file:/repo/.clang-format --dry-run --Werror     "/work/alternate/$emitter"     "$src/test/vm/unit/emitter_tests.cpp" /bench/check_shift.cpp

cmake -S /bench -B "$build" -G Ninja     -DCATEGORY_MAIN_DIR="$src"     -DCMAKE_TOOLCHAIN_FILE="$src/category/core/toolchains/gcc-avx2.cmake"     -DCMAKE_BUILD_TYPE=Release '-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG'     > "$logs/configure.log" 2>&1

for phase in baseline alternate; do
    if [[ "$phase" == alternate ]]; then
        cp "/work/alternate/$emitter" "$src/$emitter"
    fi
    sed -i '1i extern "C" void record_shift() __attribute__((weak));' "$src/$emitter"
    sed -i '/StackElemRef Emitter::shift_by_non_literal(/,/^    }$/ {
        /MONAD_DEBUG_ASSERT(value->stack_offset().has_value());/a\            if (shift_type != ShiftType::SAR && value->stack_offset()->moved_from == PrevLoc::AvxReg && record_shift) record_shift();
    }' "$src/$emitter"
    grep -q 'record_shift();' "$src/$emitter"
    printf 'Building %s\n' "$phase"
    cmake --build "$build" -j 2 --target emitter_tests check_shift contracts         > "$logs/$phase-build.log" 2>&1
    cp "$build/contracts" "/work/contracts-$phase"

    cp "$build/check_shift" "/work/check_shift-$phase"
    if [[ "$phase" == baseline ]]; then
        status=0
        "$build/emitter_tests" --gtest_filter="$regression"             > "$logs/red.log" 2>&1 || status=$?
        [[ "$status" == 1 ]]
        grep -q "^\[  FAILED  \] $regression" "$logs/red.log"
        "$build/emitter_tests" --gtest_filter="$shift_tests-$regression"             > "$logs/baseline-tests.log" 2>&1
    else
        "$build/emitter_tests" --gtest_filter="$shift_tests"             > "$logs/green.log" 2>&1
    fi
    "/work/check_shift-$phase" "$phase" "$logs/$phase"         | tee "$logs/$phase-check.log"
done

tail -3 "$logs/green.log"
for pair in {1..6}; do
    if (( pair == 1 )); then export SCAN=1; else unset SCAN; fi
    phases=(baseline alternate)
    if (( pair % 2 == 0 )); then phases=(alternate baseline); fi
    for phase in "${phases[@]}"; do
        echo "Real contracts: $pair $phase"
        "/work/contracts-$phase" /repo/test/vm/data/compile_benchmarks | tee "$logs/$pair-$phase-contracts.log"
    done
done

for stem in "$logs/"*.asm; do
    objdump -D -b binary -m i386:x86-64 -M intel "$stem.bin" > "$stem.dis"
    awk '/shift end/{exit} in_shift; /shift begin/{in_shift=1}' "$stem" > "$stem.shift"
    awk '/spill end/{exit} in_spill; /spill begin/{in_spill=1}' "$stem" > "$stem.spill"
    case "$stem" in
        *-avx-*) grep -Eq '^vmovaps .*\[rbp[^]]*\], ymm' "$stem.spill" ;;
        *-gpr-*) [[ $(grep -Ec '^mov .*\[rbp[^]]*\], ' "$stem.spill") == 4 ]] ;;
    esac
    case "$stem" in
        */alternate-sh[lr]-avx-runtime*)
            grep -Eq '^vmovaps ymm[^,]*, .*\[rbp' "$stem.shift"
            permute=vpermd
            [[ "$stem" != *-literal* ]] || permute=vpermq
            grep -q "^$permute " "$stem.shift"
            grep -qw "$permute" "$stem.dis"
            ;;
        *)
            grep -Eq '^sh[lr]d ' "$stem.shift"
            grep -Ewq 'shld|shrd' "$stem.dis"
            if grep -Eq '^vperm[dq] ' "$stem.shift"; then
                exit 1
            fi
            ;;
    esac
done
for stem in "$logs/"baseline-*-gpr-*.asm; do
    cmp "$stem.bin" "$logs/alternate-${stem##*/baseline-}.bin"
done
printf 'PASS spill stores, shift paths and byte-identical GPR controls\n'     | tee "$logs/assembly-check.log"

if [[ "$mode" == benchmark ]]; then
    {
        printf 'pair\tvariant\tcase\tns_per_shift\n'
        for pair in {1..11}; do
            phases=(baseline alternate)
            if (( pair % 2 == 0 )); then
                phases=(alternate baseline)
            fi
            for phase in "${phases[@]}"; do
                "/work/check_shift-$phase" "$phase" --benchmark |
                    awk -v pair="$pair" -v phase="$phase" 'BEGIN {OFS="\t"} { print pair, phase, $0 }'
            done
        done
    } | tee "$logs/native-benchmark.tsv"
fi
