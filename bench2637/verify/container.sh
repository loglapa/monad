#!/usr/bin/env bash
set -euo pipefail
phase=$1
src=/work/src
build=/work/build
export CC=gcc-15 CXX=g++-15
uname -m
g++-15 --version
sed -n '/^model name/p; /^flags/{p;q;}' /proc/cpuinfo

# Keep the same source and build paths so Ninja recompiles only emitter.cpp
# and relinks for the alternate. Only /work and /logs are writable mounts.
mkdir -p "$src/category" "$src/third_party"
if [[ ! -d "$src/category/vm" ]]; then
    cp -R /repo/category/{core,crypto,vm} "$src/category/"
    cp -R /repo/cmake "$src/"
    mkdir -p "$src/test"
    cp -R /repo/test/vm "$src/test/"
    cp -R /repo/third_party/openssl "$src/third_party/"
fi
for path in category/core category/crypto category/vm cmake test/vm third_party/openssl; do
    diff -qr "/repo/$path" "$src/$path"
done
for dependency in asmjit quill intx komihash cthash magic_enum unordered_dense evmc; do
    if [[ ! -d "$src/third_party/$dependency" ]]; then
        cp -R "/deps/$dependency" "$src/third_party/"
    fi
done

extract=OFF
if [[ "$phase" == alternate ]]; then
    extract=ON
fi
timeout 60 cmake -S /verify -B "$build" -G Ninja \
    -DCATEGORY_MAIN_DIR="$src" -DEXTRACT="$extract" \
    -DCMAKE_TOOLCHAIN_FILE="$src/category/core/toolchains/gcc-avx2.cmake" \
    -DCMAKE_BUILD_TYPE=Release '-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG' \
    > "/logs/$phase-configure.log" 2>&1
timeout 600 cmake --build "$build" -j 2 --target check_move \
    > "/logs/$phase-build.log" 2>&1
cp "$build/check_move" "/work/check_move-$phase"

if [[ "$phase" == baseline ]]; then
    timeout 45 "$build/check_move" memory /logs/baseline > /logs/baseline.log 2>&1
    red_status=0
    timeout 45 "$build/check_move" extract /logs/red > /logs/red.log 2>&1 ||
        red_status=$?
    test "$red_status" -eq 1
    grep -qx 'unexpected transfer path' /logs/red.log
else
    timeout 45 "$build/check_move" extract /logs/alternate > /logs/green.log 2>&1
fi

for case_name in free full-gpr full-avx full-both; do
    stem="/logs/$phase-$case_name.asm"
    objdump -D -b binary -m i386:x86-64 -M intel "$stem.bin" > "$stem.dis"
    awk '/transfer end/{exit} active; /transfer begin/{active=1}' "$stem" \
        > "$stem.transfer"
    if [[ "$phase" == alternate && ( "$case_name" == free || "$case_name" == full-gpr ) ]]; then
        test "$(grep -c '^vpextrq ' "$stem.transfer")" -eq 2
        test "$(grep -c '^vmovq ' "$stem.transfer")" -eq 2
        test "$(grep -c '^vextracti128 ' "$stem.transfer")" -eq 1
        test "$(grep -c 'vpextrq ' "$stem.dis")" -eq 2
    else
        grep -q '^vmovaps .*\[rbp' "$stem.transfer"
        test "$(grep -c '^mov [^,]*, qword ptr \[rbp' "$stem.transfer")" -eq 4
        if grep -q 'vpextrq' "$stem.transfer"; then exit 1; fi
    fi
done

clang-format-19 --style=file:/repo/.clang-format --dry-run --Werror \
    "$src/category/vm/compiler/ir/x86/emitter.cpp" \
    "$src/category/vm/compiler/ir/x86/emitter.hpp" > "/logs/$phase-format.log" 2>&1

cp /work/kernel.asm "/logs/$phase-kernel.asm"
count=$(grep -c 'vpextrq' /work/kernel.asm || true)
echo "$phase vpextrq count = $count"
if [[ $phase == alternate ]]; then test "$count" -ge 256; else test "$count" -eq 0; fi
