#include <category/core/int.hpp>
#include <category/vm/compiler/ir/x86.hpp>
#include <category/vm/host.hpp>
#include <category/vm/runtime/allocator.hpp>
#include <category/vm/utils/load_program.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    thread_local std::uint64_t shift_hits = 0;
}

extern "C" void record_shift()
{
    ++shift_hits;
}

namespace
{
    using namespace monad;
    using namespace monad::vm;
    using namespace monad::vm::runtime;
    namespace native = monad::vm::compiler::native;
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    using Revision = EvmTraits<EvmRevision::LatestStable>;

    // USDT decimals() reads one slot. Each top-level call starts cold.
    class ReadOnlyHost final : public Host
    {
        TxContext tx_context_{};

        [[noreturn]] static void unexpected()
        {
            std::cerr << "Unexpected host operation during fixture call\n";
            std::abort();
        }

        static void check_slot(bytes32_t const &key)
        {
            if (load_be<uint256_t>(key) != 9) {
                unexpected();
            }
        }

    public:
        bytes32_t
        get_storage(Address const &, bytes32_t const &key) const override
        {
            check_slot(key);
            return store_be_as<bytes32_t>(uint256_t{6});
        }

        AccessStatus
        access_storage(Address const &, bytes32_t const &key) override
        {
            check_slot(key);
            return AccessStatus::Cold;
        }

        TxContext const *get_tx_context() const override
        {
            return &tx_context_;
        }

        bool account_exists(Address const &) const override
        {
            unexpected();
        }

        StorageStatus set_storage(
            Address const &, bytes32_t const &, bytes32_t const &) override
        {
            unexpected();
        }

        uint256_t get_balance(Address const &) const override
        {
            unexpected();
        }

        std::size_t get_code_size(Address const &) const override
        {
            unexpected();
        }

        bytes32_t get_code_hash(Address const &) const override
        {
            unexpected();
        }

        std::size_t copy_code(
            Address const &, std::size_t, std::uint8_t *,
            std::size_t) const override
        {
            unexpected();
        }

        bool selfdestruct(Address const &, Address const &) override
        {
            unexpected();
        }

        vm::Result call(Message const &) override
        {
            unexpected();
        }

        bytes32_t get_block_hash(std::int64_t) const override
        {
            unexpected();
        }

        void emit_log(
            Address const &, std::uint8_t const *, std::size_t,
            bytes32_t const *, std::size_t) override
        {
            unexpected();
        }

        AccessStatus access_account(Address const &) override
        {
            unexpected();
        }

        bytes32_t
        get_transient_storage(Address const &, bytes32_t const &) const override
        {
            unexpected();
        }

        void set_transient_storage(
            Address const &, bytes32_t const &, bytes32_t const &) override
        {
            unexpected();
        }

        PageStorageStatus
        update_page(Address const &, bytes32_t const &, StorageStatus) override
        {
            unexpected();
        }
    };

    struct Call
    {
        std::string_view name;
        std::vector<std::uint8_t> input;
        uint256_t expected;
    };

    Call make_call(
        std::string_view name, std::string_view selector, uint256_t expected,
        std::initializer_list<uint256_t> args = {})
    {
        auto input = utils::parse_hex_program(selector);
        auto const selector_size = input.size();
        input.resize(selector_size + args.size() * sizeof(uint256_t));
        auto *word = input.data() + selector_size;
        for (auto const &arg : args) {
            store_be(word, arg);
            word += sizeof(arg);
        }
        return {name, std::move(input), expected};
    }

    Call amount_out(
        std::string_view name, uint256_t amount, uint256_t reserve_in,
        uint256_t reserve_out)
    {
        auto const amount_with_fee = amount * 997;
        auto const expected = (amount_with_fee * reserve_out) /
                              (reserve_in * 1000 + amount_with_fee);
        return make_call(
            name, "054d50d4", expected, {amount, reserve_in, reserve_out});
    }

    std::vector<std::uint8_t> read_program(fs::path const &path)
    {
        std::ifstream file{path};
        std::string hex;
        if (!(file >> hex) || hex.size() % 2 != 0 ||
            hex.size() / 2 > *interpreter::code_size_t::max()) {
            throw std::runtime_error(
                "cannot read bytecode from " + path.string());
        }
        return utils::parse_hex_program(hex);
    }

    void run_call(
        native::entrypoint_t entry, std::span<std::uint8_t const> program,
        Call const &call, bool measure)
    {
        constexpr std::int64_t initial_gas = 1'000'000;
        constexpr std::uint32_t memory_capacity = 4096;
        alignas(32) std::array<std::uint8_t, memory_capacity> memory{};
        auto ctx = Context::empty(memory.data(), memory_capacity);
        ReadOnlyHost host;
        ctx.host = &host;
        ctx.env.tx_context = host.get_tx_context();
        ctx.env.flags = static_cast<std::uint32_t>(CallFlags::Static);
        ctx.env.code = program.data();
        ctx.env.code_size = static_cast<std::uint32_t>(program.size());
        ctx.env.input_data = call.input.data();
        ctx.env.input_data_size = static_cast<std::uint32_t>(call.input.size());
        auto const stack = EvmStackAllocator{0}.allocate();

        auto const invoke = [&] {
            // Restore fresh-call memory and gas while reusing the backing
            // buffers.
            std::memset(ctx.memory.data, 0, ctx.memory.size);
            ctx.memory.size = 0;
            ctx.memory.cost = 0;
            ctx.gas_remaining = initial_gas;
            ctx.gas_refund = 0;
            ctx.result = {
                .offset = {}, .size = {}, .status = StatusCode::Error};
            entry(&ctx, stack.get());
        };
        auto const verify = [&] {
            if (ctx.result.status != StatusCode::Success) {
                throw std::runtime_error(
                    std::string{call.name} + " failed, runtime status " +
                    std::to_string(static_cast<unsigned>(ctx.result.status)));
            }
            auto const offset = load_le<uint256_t>(ctx.result.offset);
            if (load_le<uint256_t>(ctx.result.size) != sizeof(uint256_t) ||
                ctx.memory.size < sizeof(uint256_t) ||
                offset > ctx.memory.size - sizeof(uint256_t) ||
                load_be_unsafe<uint256_t>(
                    ctx.memory.data + static_cast<std::size_t>(offset)) !=
                    call.expected) {
                throw std::runtime_error(
                    std::string{call.name} + " returned incorrect ABI data");
            }
        };

        invoke();
        verify();
        std::cout << "  " << call.name
                  << " verified gas_used=" << initial_gas - ctx.gas_remaining
                  << '\n';
        if (!measure) {
            return;
        }

        auto const batch = [&](std::size_t iterations) {
            auto const start = Clock::now();
            for (std::size_t i = 0; i < iterations; ++i) {
                invoke();
            }
            auto const elapsed = Clock::now() - start;
            verify();
            return elapsed;
        };

        std::size_t iterations = 4096;
        while (batch(iterations) < std::chrono::milliseconds{20}) {
            iterations *= 2;
        }
        for (unsigned sample = 1; sample <= 7; ++sample) {
            auto const elapsed = batch(iterations);
            auto const ns =
                std::chrono::duration<double, std::nano>(elapsed).count();
            std::cout << "    sample=" << sample << " calls=" << iterations
                      << " elapsed_ms=" << ns / 1e6
                      << " ns_per_call=" << ns / static_cast<double>(iterations)
                      << '\n';
        }
    }

    bool run_contract(fs::path const &path, std::span<Call const> calls)
    try {
        auto const program = read_program(path);
        auto const rt = std::make_shared<asmjit::JitRuntime>();
        shift_hits = 0;
        auto const start = Clock::now();
        auto const code = native::compile<Revision>(
            rt,
            program.data(),
            interpreter::code_size_t::unsafe_from(
                static_cast<std::uint32_t>(program.size())));
        auto const elapsed = Clock::now() - start;
        auto const hits = shift_hits;
        auto const entry = code ? code->entrypoint() : nullptr;
        std::cout << path.filename().string() << " bytes=" << program.size()
                  << " compile=" << (entry ? "ok" : "failed") << " compile_ms="
                  << std::chrono::duration<double, std::milli>(elapsed).count()
                  << " shift_hits=" << hits << '\n';
        if (!entry) {
            return false;
        }
        for (auto const &call : calls) {
            run_call(entry, program, call, true);
        }
        return true;
    }
    catch (std::exception const &error) {
        std::cerr << path.filename().string() << ": " << error.what() << '\n';
        return false;
    }
}

int main(int argc, char **argv)
{
    if (argc != 2 || !fs::path{argv[1]}.is_absolute()) {
        std::cerr << "usage: contracts ABSOLUTE_DATA_DIRECTORY\n";
        return EXIT_FAILURE;
    }
    fs::path const data_dir{argv[1]};
    std::array const uniswap{
        amount_out("getAmountOut/small", 1000, 10'000, 20'000),
        amount_out(
            "getAmountOut/large",
            0x100000000000000000_u256,
            0x8000000000000000000_u256,
            0x5000000000000000000_u256),
    };
    std::array const uniswap_v3{
        make_call(
            "factory()",
            "c45a0155",
            0x1f98431c8ad98523631ae4a59f267346ea31f984_u256),
        make_call(
            "WETH9()",
            "4aa4a4fc",
            0xc02aaa39b223fe8d0a0e5c4f27ead9083c756cc2_u256),
    };
    std::array const usdt{make_call("decimals()", "313ce567", 6)};

    std::cout << std::fixed << std::setprecision(3);
    bool extra_ok = true;
    for (auto const &file : fs::directory_iterator("/bench/inputs")) {
        if (std::getenv("SCAN") && file.path().extension().empty()) {
            extra_ok &= run_contract(file.path(), {});
        }
    }
    bool const uniswap_ok = run_contract(data_dir / "uniswap", uniswap);
    bool const uniswap_v3_ok =
        run_contract(data_dir / "uniswap_v3", uniswap_v3);
    bool const usdt_ok = run_contract(data_dir / "usdt", usdt);
    return extra_ok && uniswap_ok && uniswap_v3_ok && usdt_ok ? EXIT_SUCCESS
                                                              : EXIT_FAILURE;
}
