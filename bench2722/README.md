# Monad #2722 Barrett reduction benchmark

Copy this directory into the Monad root as `bench2722`. The benchmark was
developed against Monad `17f6513dd45d462c9bb66a1df1cba72711030214`.

## Dependency checkout

From the Monad root, initialize only the intx submodule:

```bash
git submodule update --init --depth 1 -- third_party/intx
git ls-tree HEAD third_party/intx
git -C third_party/intx rev-parse HEAD
```

The tested checkout pins public [chfast/intx](https://github.com/chfast/intx)
at `48870fa889d7be2c6d0fc737c95a4f300d54db8c`. An existing checkout of that
revision works as a read-only mount if its root is passed as the third
argument to `run.sh`. Only the intx header is used for the reference results.
A full Monad build and its other submodules are unnecessary.

## Run inside Docker

Run these commands from the Monad root. The build uses the Docker daemon's
legacy builder so the resource limits apply to its installation container.
Use a fresh output directory alongside the checkout.

```bash
src=$(pwd -P)
out=$(mktemp -d "$src/../bench2722-results.XXXXXXXX")
image=monad-bench2722:local
DOCKER_BUILDKIT=0 docker build --force-rm --platform linux/amd64 \
  --cpu-period 100000 --cpu-quota 200000 --memory 2g --memory-swap 2g \
  --tag "$image" "$src/bench2722"
docker run --rm --name "$(basename "$out")" \
  --platform linux/amd64 --cpus 2 --memory 2g --memory-swap 2g --network none \
  --user "$(id -u):$(id -g)" \
  --mount "type=bind,src=$src,dst=/src,readonly" \
  --mount "type=bind,src=$out,dst=/out" \
  -e TIMING=0 "$image" /src/bench2722/run.sh /src /out
```

The default checks correctness and emits assembly. On a confirmed native
x86-64 Docker host with Haswell-class CPU features, change `-e TIMING=0` to
`-e TIMING=1` to collect timings as well. Never collect timings under amd64
emulation. Optional `-e REPEATS=5` and `-e ROUNDS=2048` set the number of
samples and sweeps over 512 input pairs per sample. Each sample warms up the
kernel first. Use the same image and settings across runs. The Ubuntu image
tag and APT repositories can change, so retain the image ID and
`environment.txt` when comparing across hosts.

## What the matrix measures

The C++ harness instantiates the upstream Barrett `udivrem`, `addmod`,
`mulmod`, and `mulmod_const` for each of their four denominator intervals
and their catch-all aliases. Correctness checks compare both quotient and
remainder for `udivrem`, and remainders for the other operations, with intx.
They use interval endpoints and neighbors, fixed-seed divisors at each
supported bit width, and boundary and fixed-seed random operands.

The standalone build uses GCC 15 and Clang 19 with libstdc++ from GCC 15.
It uses the Haswell toolchain's `-march=haswell` and the project's hardened
Release code-generation flags (`-O3 -DNDEBUG`, GNU C++26, bounds traps,
strict flexible arrays, zero auto initialization and libstdc++ assertions).
An out-of-line wrapper represents the call site so the always-inlined Barrett
chain inherits the GCC attribute in the macro-on configuration. The driver
is built once per compiler and reused across its variants. The macro-off
variants use an output-directory overlay that changes just the GCC definition
in `uint256.hpp`. Clang's upstream definition already expands to empty.

| Variant | Header macro | Translation-unit vectorizer flags |
| --- | --- | --- |
| `macro-on` | Upstream | Compiler defaults |
| `macro-off` | Empty | Compiler defaults |
| `no-loop` | Empty | GCC `-fno-tree-loop-vectorize` or Clang `-fno-vectorize` |
| `no-slp` | Empty | GCC `-fno-tree-slp-vectorize` or Clang `-fno-slp-vectorize` |
| `no-vector` | Empty | Both disables for the respective compiler |

Timings include the out-of-line call and result store. They measure reused
reciprocals at one fixed divisor per alias (64, 128, 192 or 256 bits, and 256
for catch-all) on a repeating set of inputs. Comparison across variants of a
given compiler and kernel holds the driver and input workload constant.
Reciprocal construction, random input generation, intx checks and checksum
calculation occur outside timed regions. The results describe the isolated
kernels and their fixed workload.

Each output subdirectory contains compiler versions, CPU and cgroup settings,
exact compile commands, the overlay diff, per-variant correctness and
vectorizer reports, and object disassembly with relocations. `assembly.csv`
compares encodings and disassembly within each compiler and counts
instructions mentioning vector registers, including data movement. Native
timing mode also writes raw samples and per-kernel medians, and checks timed
checksums across all variants and repeats.
