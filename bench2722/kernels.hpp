#pragma once

#include <category/core/runtime/uint256.hpp>

using monad::uint256_t;
namespace barrett = monad::barrett;
using Division = monad::div_result<uint256_t>;

// Each entry names a production reciprocal specialization and a representative
// divisor width for timing.
#define BARRETT_INTERVALS(entry)                                               \
    entry(_1_65, 64)                                                            \
    entry(_65_129, 128)                                                         \
    entry(_129_193, 192)                                                        \
    entry(_193_256, 256)                                                        \
    entry(, 256)

#define BARRETT_KERNELS(entry, suffix)                                         \
    entry(Division, udivrem, suffix, x, rec)                                    \
    entry(uint256_t, addmod, suffix, x, y, rec)                                 \
    entry(uint256_t, mulmod, suffix, x, y, rec)                                 \
    entry(uint256_t, mulmod_const, suffix, x, rec)

#define DECLARE_KERNEL(result, op, suffix, ...)                                \
    extern "C" void bench_##op##suffix(                                        \
        result &, uint256_t const &, uint256_t const &,                         \
        barrett::op##_reciprocal##suffix const &);

#define DECLARE_INTERVAL(suffix, width) BARRETT_KERNELS(DECLARE_KERNEL, suffix)
BARRETT_INTERVALS(DECLARE_INTERVAL)
#undef DECLARE_INTERVAL
#undef DECLARE_KERNEL
