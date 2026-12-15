#include "kernels.hpp"

#include <intx/intx.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string_view>
#include <vector>

// Reciprocal setup uses an upstream release assertion. Only its failure
// handler is supplied here to avoid linking the rest of monad_core.
extern "C" [[noreturn]] void monad_assertion_failed(
    char const *expr, char const *function, char const *file, long line,
    char const *message)
{
    std::fprintf(stderr, "%s:%ld: %s: %s%s%s\n", file, line, function,
                 expr ? expr : "abort", message ? ": " : "",
                 message ? message : "");
    std::abort();
}

namespace
{
    constexpr size_t sample_count = 512;
    constexpr size_t random_checks = 256;
    constexpr uint256_t all_ones = ~uint256_t{0};
    using Clock = std::chrono::steady_clock;

    enum class Operation
    {
        udivrem,
        addmod,
        mulmod,
        mulmod_const
    };

    struct Input
    {
        uint256_t x;
        uint256_t y;
    };

    uint256_t random_word(std::mt19937_64 &rng)
    {
        return {rng(), rng(), rng(), rng()};
    }

    uint256_t divisor_for_width(std::mt19937_64 &rng, size_t width)
    {
        auto const top = uint256_t{1} << (width - 1);
        return top | (random_word(rng) & (top - 1));
    }

    intx::uint256 as_intx(uint256_t const &x)
    {
        return {x[0], x[1], x[2], x[3]};
    }

    template <typename Rec>
    Rec make_reciprocal(uint256_t const &d, uint256_t const &multiplier)
    {
        if constexpr (Rec::MULTIPLIER_BITS != 0) {
            return Rec{multiplier, d};
        }
        else {
            return Rec{d};
        }
    }

    template <Operation Op, typename Result>
    bool matches(Result const &got, Input const &input, uint256_t const &d,
                 uint256_t const &multiplier)
    {
        auto const x = as_intx(input.x);
        auto const y = as_intx(input.y);
        auto const denominator = as_intx(d);
        if constexpr (Op == Operation::udivrem) {
            auto const ref = intx::udivrem(x, denominator);
            return as_intx(got.quot) == ref.quot && as_intx(got.rem) == ref.rem;
        }
        else if constexpr (Op == Operation::addmod) {
            return as_intx(got) == intx::addmod(x, y, denominator);
        }
        else if constexpr (Op == Operation::mulmod) {
            return as_intx(got) == intx::mulmod(x, y, denominator);
        }
        else {
            return as_intx(got) ==
                   intx::mulmod(x, as_intx(multiplier), denominator);
        }
    }

    template <Operation Op, typename Result, typename Rec>
    void check(
        std::string_view name,
        void (*kernel)(Result &, uint256_t const &, uint256_t const &, Rec const &))
    {
        std::mt19937_64 rng{2722};
        auto const lo = Rec::MIN_DENOMINATOR;
        auto const hi = Rec::MAX_DENOMINATOR;
        std::vector<uint256_t> divisors{lo, lo + 1, hi - 1, hi};
        for (size_t width = Rec::MIN_DENOMINATOR_BITS;
             width <= Rec::MAX_DENOMINATOR_BITS; ++width) {
            auto const d = divisor_for_width(rng, width);
            if (lo <= d && d <= hi) {
                divisors.push_back(d);
            }
        }
        size_t cases = 0;
        for (auto const &d : divisors) {
            auto const compare = [&](Rec const &rec, Input const &input,
                                     uint256_t const &multiplier) {
                Result got{};
                kernel(got, input.x, input.y, rec);
                if (!matches<Op>(got, input, d, multiplier)) {
                    std::cerr << "FAIL " << name << " case=" << cases
                              << " d=" << d.to_string(16)
                              << " x=" << input.x.to_string(16)
                              << " y=" << input.y.to_string(16)
                              << " multiplier=" << multiplier.to_string(16) << '\n';
                    std::exit(EXIT_FAILURE);
                }
                ++cases;
            };

            auto const multiplier = random_word(rng);
            auto const rec = make_reciprocal<Rec>(d, multiplier);
            std::array<uint256_t, 7> const boundary{
                uint256_t{0}, uint256_t{1}, d - 1, d, d + 1, all_ones - 1, all_ones};
            for (auto const &x : boundary) {
                for (auto const &y : boundary) {
                    compare(rec, {x, y}, multiplier);
                }
            }
            for (size_t i = 0; i < random_checks; ++i) {
                compare(rec, {random_word(rng), random_word(rng)}, multiplier);
            }
            if constexpr (Op == Operation::mulmod_const) {
                for (auto const &m : boundary) {
                    auto const edge_rec = make_reciprocal<Rec>(d, m);
                    for (auto const &x : boundary) {
                        compare(edge_rec, {x, {}}, m);
                    }
                }
            }
        }
        std::cout << "PASS " << name << ' ' << cases << " intx comparisons\n";
    }

    uint64_t low_word(uint256_t const &v)
    {
        return v[0];
    }

    uint64_t low_word(Division const &v)
    {
        return v.quot[0] ^ v.rem[0];
    }

    template <typename Result, typename Rec>
    void time_kernel(
        std::string_view name, size_t width, size_t rounds,
        void (*kernel)(Result &, uint256_t const &, uint256_t const &, Rec const &))
    {
        std::mt19937_64 rng{2722};
        auto const d = divisor_for_width(rng, width);
        auto const multiplier = random_word(rng);
        auto const rec = make_reciprocal<Rec>(d, multiplier);
        std::array<Input, sample_count> inputs;
        for (auto &input : inputs) {
            input = {random_word(rng), random_word(rng)};
        }
        std::array<Result, sample_count> outputs;
        auto const batch = [&] {
            for (size_t i = 0; i < inputs.size(); ++i) {
                kernel(outputs[i], inputs[i].x, inputs[i].y, rec);
            }
        };
        for (size_t i = 0; i < 8; ++i) {
            batch();
        }
        auto const start = Clock::now();
        for (size_t i = 0; i < rounds; ++i) {
            batch();
        }
        auto const elapsed = std::chrono::duration<double, std::nano>(
            Clock::now() - start);
        uint64_t checksum = 0;
        for (auto const &result : outputs) {
            checksum += low_word(result);
        }
        std::cout << name << ',' << width << ',' << rounds * sample_count << ','
                  << elapsed.count() / static_cast<double>(rounds * sample_count)
                  << ',' << checksum << '\n';
    }
}

int main(int argc, char **argv)
{
    size_t rounds = 0;
    if (argc == 3 && std::string_view{argv[1]} == "--time") {
        std::string_view const value{argv[2]};
        auto const end = value.data() + value.size();
        auto const parsed = std::from_chars(value.data(), end, rounds);
        if (parsed.ec != std::errc{} || parsed.ptr != end || rounds == 0 ||
            rounds > 1000000) {
            return EXIT_FAILURE;
        }
    }
    else if (argc != 2 || std::string_view{argv[1]} != "--check") {
        std::cerr << "usage: bench --check | --time ROUNDS\n";
        return EXIT_FAILURE;
    }

#define RUN_KERNEL(result, op, suffix, ...)                                   \
    if (rounds == 0) {                                                          \
        check<Operation::op>(#op #suffix, bench_##op##suffix);                 \
    }                                                                          \
    else {                                                                     \
        time_kernel(#op #suffix, divisor_width, rounds, bench_##op##suffix);   \
    }

#define RUN_INTERVAL(suffix, width)                                            \
    {                                                                          \
        constexpr size_t divisor_width = width;                                \
        BARRETT_KERNELS(RUN_KERNEL, suffix)                                     \
    }
    BARRETT_INTERVALS(RUN_INTERVAL)
#undef RUN_INTERVAL
#undef RUN_KERNEL
}
