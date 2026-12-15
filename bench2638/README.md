# Monad #2638 shift benchmark

Copy this directory to `bench2638/` inside a Monad checkout at
`17f6513dd45d462c9bb66a1df1cba72711030214`. The runner takes the baseline
emitter and test from that commit, then applies the bundled patches in an
output directory. It builds both variants with the same GCC 15, Haswell, and
`-O2` settings. The baseline and alternate see the same regression test.

## GitHub Actions or a local x86-64 Linux runner

Use an x86-64 Linux runner with AVX2 and a local Docker daemon. From the Monad
checkout, initialize the pinned dependencies and prepare the toolchain image.
The Dockerfile uses the public Ubuntu 26.04 base and packages.

```bash
git submodule update --init --depth 1 -- \
  third_party/asmjit third_party/quill third_party/intx third_party/komihash \
  third_party/cthash third_party/magic_enum third_party/unordered_dense third_party/evmc
DOCKER_BUILDKIT=0 docker build --platform linux/amd64 \
  --cpu-period 100000 --cpu-quota 200000 --memory 2g --memory-swap 2g \
  -t monad-2638:local bench2638
MONAD_IMAGE=monad-2638:local ./bench2638/run.sh benchmark
```

For an Actions job use these as shell steps on an x86-64
`ubuntu-24.04` or equivalent self-hosted runner. Run `verify` for correctness
and assembly alone. `MONAD_CPUSET` can pin the run to an available logical
CPU. `MONAD_OUT` can name an empty output directory outside the checkout.
The default is a new sibling directory. `MONAD_REPO` can point to a separate
checkout and `MONAD_DEPS` to another checkout containing the same eight pinned
dependencies. The run container uses two CPUs, 2 GiB of RAM, and no network.

For the local layout with `repo/` and `bench/` as siblings, the pre-existing
`monad-1636-verify:local` image is the default. Run this from their parent
directory.

```bash
MONAD_DEPS=/path/to/monad-with-dependencies ./bench/run.sh verify
```

## What the run checks

- The focused upstream regression checks `SHL`, `SHR`, and `SAR` with immediate
  and runtime counts, both spill origins, and a live copy of the spilled input.
  The baseline must fail the result-location assertions for the six
  AVX-origin cases. The alternate must pass the regression and existing
  emitter shift tests.
- The harness adds 360 full-width result checks, including positive and negative
  inputs, limb boundaries, zero, and wide out-of-range counts. It uses actual
  Monad emitter operations for register materialization, stack stores,
  `SWAP1`, and shifts. The emitter handles `SWAP1` by reordering virtual
  stack entries. Explicit location setup ensures each shifted value is
  stack-only and has the intended spill origin.
- AsmJit logs isolate the spill and shift. GNU objdump also disassembles the
  executed allocations from their binary dumps. The checks require vector
  stores for AVX spills and four scalar stores for GPR spills. The alternate
  AVX cases must contain the aligned vector reload and vector permutation.
  Baseline cases and alternate GPR cases must contain the scalar shift. The
  GPR-origin allocation dumps must be byte-identical across variants.

## Timing

The harness measures 64 unrolled spill, swap, shift and accumulate sequences
per JIT call. Each case uses count 129. Its immediate and register-resident
forms exercise different emitter algorithms. Every sample warms up for 5,000
calls, times 100,000 calls, and checks the full 256-bit sum before and after.
The 11 pairs alternate variant order and write
`logs/native-benchmark.tsv`. Report medians and variability across paired
samples, retaining the GPR cases as controls for drift. Each sample measures
wall-clock nanoseconds per sequence, including setup, accumulation, and
amortized JIT call overhead. The kernel uses hot spill slots with ample SIMD
registers. Real contracts may have different consumer instructions, live
ranges, register pressure, and memory behavior. Verification can run under
amd64 translation. Benchmark mode requires native x86-64 Linux.
