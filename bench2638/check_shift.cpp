#include <category/core/runtime/uint256.hpp>
#include <category/vm/compiler/ir/basic_blocks.hpp>
#include <category/vm/compiler/ir/x86/emitter.hpp>
#include <category/vm/evm/opcodes.hpp>
#include <category/vm/runtime/allocator.hpp>
#include <test/vm/utils/test_context.hpp>

#include <asmjit/core/jit_allocator.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

static unsigned hits = 0;

extern "C" void record_shift()
{
    ++hits;
}

namespace
{
    using namespace monad;
    using namespace monad::vm;
    using namespace monad::vm::compiler;
    using namespace monad::vm::compiler::native;
    using namespace monad::vm::runtime;

    constexpr uint256_t negative{
        0x0123456789abcdef,
        0xfedcba9876543210,
        0x800000000000005a,
        0x95aa96696996aa55};

    struct Operation
    {
        EvmOpCode opcode;
        std::string_view name;
        void (Emitter::*emit)();
        uint256_t (*reference)(uint256_t const &, uint256_t const &);
    };

    constexpr Operation operations[]{
        {SHL,
         "shl",
         &Emitter::shl,
         [](uint256_t const &value, uint256_t const &count) {
             return value << count;
         }},
        {SHR,
         "shr",
         &Emitter::shr,
         [](uint256_t const &value, uint256_t const &count) {
             return value >> count;
         }},
        {SAR,
         "sar",
         &Emitter::sar,
         [](uint256_t const &value, uint256_t const &count) {
             return sar(count, value);
         }},
    };

    void require(bool condition, std::string_view message)
    {
        if (!condition) {
            throw std::runtime_error(std::string{message});
        }
    }

    void emit_shift(
        Emitter &emit, Operation const &op, bool avx_origin, bool literal_count,
        uint256_t const &value, uint256_t const &count, bool alternate)
    {
        auto &stack = emit.get_stack();
        emit.push(count);
        if (!literal_count) {
            emit.mov_stack_index_to_general_reg(stack.top_index());
            stack.spill_literal(stack.get(stack.top_index()));
        }

        emit.push(value);
        auto const index = stack.top_index();
        auto const input = stack.get(index);
        emit.checked_debug_comment("spill begin");
        if (avx_origin) {
            emit.mov_stack_index_to_avx_reg(index);
        }
        else {
            emit.mov_stack_index_to_general_reg(index);
        }
        stack.spill_literal(input);
        emit.mov_stack_index_to_stack_offset(index);
        require(
            (avx_origin ? stack.spill_avx_reg(input)
                        : stack.spill_general_reg(input)) == nullptr,
            "spill needed another store");
        emit.checked_debug_comment("spill end");
        require(
            input->stack_offset() && !input->avx_reg() &&
                !input->general_reg() && !input->literal(),
            "input must be stack-only");
        require(
            input->stack_offset()->moved_from ==
                (avx_origin ? PrevLoc::AvxReg : PrevLoc::GprReg),
            "incorrect spill provenance");

        emit.swap(1);
        emit.checked_debug_comment("shift begin");
        auto const before = hits;
        (emit.*op.emit)();
        require(
            hits - before ==
                static_cast<unsigned>(
                    avx_origin && !literal_count && op.opcode != SAR),
            "incorrect dispatch counter");
        emit.checked_debug_comment("shift end");

        auto const result = stack.get(stack.top_index());
        if (literal_count && count == 0) {
            require(result == input, "zero shift must preserve input");
        }
        else if (literal_count && count >= 256 && op.opcode != SAR) {
            require(
                result->literal() && result->literal()->value == 0,
                "oversize logical shift must fold to zero");
        }
        else {
            bool const expect_avx =
                alternate && avx_origin && !literal_count && op.opcode != SAR;
            require(
                result->avx_reg().has_value() == expect_avx &&
                    result->general_reg().has_value() != expect_avx,
                "incorrect shift result location");
        }
    }

    void dump_code(
        asmjit::JitRuntime &rt, entrypoint_t entry, std::string const &path)
    {
        asmjit::JitAllocator::Span span;
        require(
            rt.allocator().query(
                asmjit::Out{span}, reinterpret_cast<void *>(entry)) ==
                asmjit::kErrorOk,
            "could not read JIT allocation");
        std::ofstream code{path + ".bin", std::ios::binary};
        code.write(
            static_cast<char const *>(span.rx()),
            static_cast<std::streamsize>(span.size()));
        require(code.good(), "could not write JIT allocation");
    }

    double
    run(Operation const &op, bool avx_origin, bool literal_count,
        uint256_t value, uint256_t const &count, bool alternate,
        size_t repetitions, bool measure, std::string const &path)
    {
        // For the unrolled kernel, each shifted value feeds a wrapping sum.
        // The IR provides the same stack bounds as the emitted operations.
        bool const sum = repetitions > 1;
        std::vector<uint8_t> code;
        if (sum) {
            code.push_back(PUSH0);
        }
        for (size_t i = 0; i < repetitions; ++i) {
            code.insert(code.end(), {PUSH0, PUSH0, SWAP1, op.opcode});
            if (sum) {
                code.push_back(ADD);
            }
        }
        code.insert(code.end(), {PUSH0, RETURN});
        auto const ir = basic_blocks::BasicBlocksIR::unsafe_from(code);
        asmjit::JitRuntime rt;
        Emitter emit{
            rt,
            ir.codesize,
            {.asm_log_path = path.empty() ? nullptr : path.c_str()}};
        (void)emit.begin_new_block(ir.blocks()[0]);

        uint256_t expected{};
        if (sum) {
            emit.push(0);
        }
        for (size_t i = 0; i < repetitions; ++i) {
            emit_shift(
                emit, op, avx_origin, literal_count, value, count, alternate);
            expected += op.reference(value, count);
            if (sum) {
                emit.add();
            }
            value += 0x32bb8dff56a25163;
        }
        emit.push(0);
        emit.return_();
        auto const entry = emit.finish_contract(rt);
        emit.flush_debug_logger();
        require(entry != nullptr, "could not compile JIT code");
        if (!path.empty()) {
            dump_code(rt, entry, path);
        }

        auto const memory = EvmStackAllocator{0}.allocate();
        monad::vm::test::TestContext ctx;
        ctx->gas_remaining = 1'000'000'000'000LL;
        constexpr size_t warmup = 5'000;
        constexpr size_t iterations = 100'000;
        auto const check_result = [&] {
            require(
                ctx->result.status == StatusCode::Success &&
                    load_le<uint256_t>(ctx->result.offset) == 0 &&
                    load_le<uint256_t>(ctx->result.size) == expected,
                "incorrect JIT shift checksum");
        };
        for (size_t i = 0; i < (measure ? warmup : 1); ++i) {
            entry(&*ctx, memory.get());
        }
        check_result();
        if (!measure) {
            return 0;
        }

        auto const start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            entry(&*ctx, memory.get());
        }
        auto const elapsed = std::chrono::steady_clock::now() - start;
        check_result();
        return std::chrono::duration<double, std::nano>(elapsed).count() /
               static_cast<double>(iterations * repetitions);
    }
}

int main(int argc, char **argv)
try {
    require(
        argc == 3,
        "usage: check_shift {baseline|alternate} {log-prefix|--benchmark}");
    std::string_view const variant{argv[1]};
    require(variant == "baseline" || variant == "alternate", "invalid variant");
    bool const alternate = variant == "alternate";
    std::string_view const output{argv[2]};
    bool const measure = output == "--benchmark";
    constexpr size_t repetitions = 64;
    std::array<uint256_t, 15> const counts{
        0,
        1,
        31,
        32,
        63,
        64,
        127,
        128,
        129,
        191,
        192,
        255,
        256,
        257,
        (uint256_t{1} << 192) | 1};
    for (auto const &op : operations) {
        for (bool const avx_origin : {false, true}) {
            for (bool const literal_count : {false, true}) {
                auto const name = std::string{op.name} +
                                  (avx_origin ? "-avx" : "-gpr") +
                                  (literal_count ? "-literal" : "-runtime");
                try {
                    if (measure) {
                        auto const time =
                            run(op,
                                avx_origin,
                                literal_count,
                                negative,
                                129,
                                alternate,
                                repetitions,
                                true,
                                {});
                        std::cout << name << '\t' << time << '\n';
                        continue;
                    }
                    auto const prefix = std::string{output} + "-" + name;
                    for (auto const &value : {negative, ~negative}) {
                        for (auto const &count : counts) {
                            run(op,
                                avx_origin,
                                literal_count,
                                value,
                                count,
                                alternate,
                                1,
                                false,
                                value == negative && count == 129
                                    ? prefix + ".asm"
                                    : "");
                        }
                    }
                    run(op,
                        avx_origin,
                        literal_count,
                        negative,
                        129,
                        alternate,
                        repetitions,
                        false,
                        prefix + "-kernel.asm");
                    std::cout << "PASS " << name
                              << " (30 inputs and kernel checksum)\n";
                }
                catch (std::exception const &error) {
                    throw std::runtime_error(name + ": " + error.what());
                }
            }
        }
    }
    return EXIT_SUCCESS;
}
catch (std::exception const &error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
}
