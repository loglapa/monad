#include "kernels.hpp"

// The production header undefines the macro at its end. Repeat its definition
// here so the always-inlined Barrett chain inherits the experiment's setting
// at the outermost boundary. The same source builds every variant.
#if defined(__GNUC__) && !defined(__clang__) && !defined(BENCH_MACRO_OFF)
    #define BENCH_NO_VECTORIZE __attribute__((optimize("no-tree-vectorize")))
#else
    #define BENCH_NO_VECTORIZE
#endif

#define DEFINE_KERNEL(result, op, suffix, ...)                                 \
    extern "C" BENCH_NO_VECTORIZE [[gnu::noinline]] void bench_##op##suffix(    \
        result &out, uint256_t const &x, [[maybe_unused]] uint256_t const &y,    \
        barrett::op##_reciprocal##suffix const &rec)                            \
    {                                                                          \
        out = barrett::op(__VA_ARGS__);                                        \
    }

#define DEFINE_INTERVAL(suffix, width) BARRETT_KERNELS(DEFINE_KERNEL, suffix)
BARRETT_INTERVALS(DEFINE_INTERVAL)
#undef DEFINE_INTERVAL
#undef DEFINE_KERNEL
