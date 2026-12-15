#include <category/vm/compiler/ir/x86.hpp>
#include <category/core/runtime/uint256.hpp>
#include <category/vm/compiler/ir/basic_blocks.hpp>
#include <category/vm/compiler/ir/x86/emitter.hpp>
#include <category/vm/evm/opcodes.hpp>
#include <category/vm/evm/traits.hpp>
#include <category/vm/runtime/allocator.hpp>
#include <test/vm/utils/test_context.hpp>

#include <asmjit/core/jit_allocator.h>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace monad;
    using namespace monad::vm;
    using namespace monad::vm::compiler;
    using namespace monad::vm::compiler::native;
    using namespace monad::vm::runtime;
    using monad::vm::compiler::basic_blocks::BasicBlocksIR;

    constexpr uint256_t distinct{
        0x0123456789abcdef, 0xfedcba9876543210,
        0x800000000000005a, 0x55aa96696996aa55};
    constexpr auto revision = EvmRevision::Osaka;

    void require(bool condition, std::string_view message)
    {
        if (!condition) {
            throw std::runtime_error(std::string{message});
        }
    }

    StackElemRef vector_value(Emitter &emit, uint256_t const &value)
    {
        auto &stack = emit.get_stack();
        emit.push(value);
        auto const index = stack.top_index();
        emit.mov_stack_index_to_avx_reg(index);
        auto elem = stack.get(index);
        stack.spill_literal(elem);
        return elem;
    }

    void use_gprs_only(Emitter &emit, StackElemRef const &elem)
    {
        auto &stack = emit.get_stack();
        require(elem->general_reg().has_value(), "missing GPR destination");
        require(stack.spill_avx_reg(elem) == nullptr, "unexpected SIMD spill");
        if (elem->stack_offset()) {
            stack.spill_stack_offset(elem);
        }
    }

    void check_move(
        uint256_t const &value, bool full_gpr, bool full_avx,
        bool expect_extract, std::string const &path)
    {
        asmjit::JitRuntime rt;
        std::vector<uint8_t> bytecode(
            1 + (full_gpr ? GENERAL_REG_COUNT : 0) +
                (full_avx ? AVX_REG_COUNT - 1 : 0),
            PUSH0);
        bytecode.insert(bytecode.end(), {PUSH0, RETURN});
        auto const ir =
            BasicBlocksIR::unsafe_from<EvmTraits<revision>>(std::move(bytecode));
        Emitter emit{rt, ir.codesize,
                     {.asm_log_path = path.empty() ? nullptr : path.c_str()}};
        (void)emit.begin_new_block(ir.blocks()[0]);
        auto &stack = emit.get_stack();

        for (int32_t i = 0; full_gpr && i < GENERAL_REG_COUNT; ++i) {
            emit.push(distinct + i + 1);
            emit.mov_stack_index_to_general_reg(i);
            stack.spill_literal(stack.get(i));
        }

        auto const elem = vector_value(emit, value);
        auto const transfer_index = stack.top_index();
        auto const src = *elem->avx_reg();
        for (int32_t i = 1; full_avx && i < AVX_REG_COUNT; ++i) {
            vector_value(emit, distinct + i + 100);
        }
        require(stack.has_free_general_reg() != full_gpr, "GPR pressure");
        require(stack.has_free_avx_reg() != full_avx, "SIMD pressure");

        emit.checked_debug_comment("transfer begin");
        emit.mov_stack_index_to_general_reg(transfer_index);
        emit.checked_debug_comment("transfer end");
        require(elem->avx_reg() && elem->avx_reg()->reg == src.reg,
                "source SIMD allocation changed");
        bool const extracted = !elem->stack_offset();
        if (full_avx) {
            for (int32_t i = 1; i < AVX_REG_COUNT; ++i) {
                auto const neighbor = stack.get(transfer_index + i);
                require(neighbor->avx_reg().has_value() && !neighbor->stack_offset(),
                        "unrelated SIMD value spilled");
            }
        }

        for (int32_t i = 1; full_avx && i < AVX_REG_COUNT; ++i) {
            emit.pop();
        }
        use_gprs_only(emit, elem);
        int32_t victim = -1;
        if (full_gpr) {
            // Return the evicted GPR value as offset as well as the tested
            // transfer as size. Locate the victim through allocator state.
            for (int32_t i = 0; i < GENERAL_REG_COUNT; ++i) {
                if (!stack.get(i)->general_reg()) {
                    require(victim == -1 && stack.get(i)->stack_offset(),
                            "unexpected GPR spill");
                    victim = i;
                }
            }
            require(victim >= 0, "expected a live GPR spill");
            emit.dup(static_cast<uint8_t>(transfer_index - victim + 1));
        }
        else {
            emit.push(0);
        }
        emit.return_();
        auto const entry = emit.finish_contract(rt);
        emit.flush_debug_logger();
        if (!path.empty()) {
            asmjit::JitAllocator::Span span;
            require(rt.allocator().query(asmjit::Out{span}, reinterpret_cast<void *>(entry)) ==
                        asmjit::kErrorOk,
                    "could not read JIT allocation");
            std::ofstream code{path + ".bin", std::ios::binary};
            code.write(static_cast<char const *>(span.rx()),
                       static_cast<std::streamsize>(span.size()));
            require(code.good(), "could not write JIT allocation");
        }
        auto const memory = EvmStackAllocator{0}.allocate();
        monad::vm::test::TestContext ctx;
        ctx->gas_remaining = 1'000'000;
        entry(&*ctx, memory.get());
        require(ctx->result.status == StatusCode::Success, "JIT execution failed");
        auto const actual = load_le<uint256_t>(ctx->result.size);
        for (size_t word = 0; word < 4; ++word) {
            if (actual[word] != value[word]) {
                throw std::runtime_error("incorrect word " + std::to_string(word));
            }
        }
        if (full_gpr) {
            auto const spill = load_le<uint256_t>(ctx->result.offset);
            require(spill == distinct + victim + 1,
                    "evicted GPR value changed");
        }
        require(extracted == (expect_extract && !full_avx),
                "unexpected transfer path");
    }

    void check_clz(uint256_t const &value, bool full_avx)
    {
        asmjit::JitRuntime rt;
        std::vector<uint8_t> bytecode(full_avx ? AVX_REG_COUNT : 1, PUSH0);
        bytecode.insert(bytecode.end(), {CLZ, PUSH0, RETURN});
        auto const ir =
            BasicBlocksIR::unsafe_from<EvmTraits<revision>>(std::move(bytecode));
        Emitter emit{rt, ir.codesize};
        (void)emit.begin_new_block(ir.blocks()[0]);
        if (full_avx) {
            for (int32_t i = 1; i < AVX_REG_COUNT; ++i) {
                vector_value(emit, distinct + i);
            }
        }
        vector_value(emit, value);
        emit.clz();
        emit.push(0);
        emit.return_();
        auto const entry = emit.finish_contract(rt);
        auto const memory = EvmStackAllocator{0}.allocate();
        monad::vm::test::TestContext ctx;
        ctx->gas_remaining = 1'000'000;
        entry(&*ctx, memory.get());
        require(ctx->result.status == StatusCode::Success &&
                    load_le<uint256_t>(ctx->result.size) == countl_zero(value),
                "CLZ regression");
    }

    void benchmark(bool measure)
    {
        constexpr int32_t transfers = 128;
        constexpr size_t warmup = 10'000;
        constexpr size_t iterations = 300'000;
        auto rt = std::make_shared<asmjit::JitRuntime>();
        // Four CALLVALUEs fill the three GPR groups, so the fourth result
        // naturally uses a SIMD register. Keep that value and a running sum.
        std::vector<uint8_t> bytecode{
            CALLVALUE, CALLVALUE, CALLVALUE, CALLVALUE, SWAP3, POP, POP, POP, PUSH0};
        for (int32_t i = 0; i < transfers; ++i) {
            bytecode.insert(bytecode.end(), {DUP2, NOT, DUP1, ADD, ADD});
        }
        bytecode.insert(bytecode.end(), {PUSH0, RETURN});
        auto const ir =
            BasicBlocksIR::unsafe_from<EvmTraits<revision>>(std::move(bytecode));
        auto const program = compile_basic_blocks<EvmTraits<revision>>(
            rt, ir, {.asm_log_path = measure ? nullptr : "/work/kernel.asm"});
        auto const entry = program->entrypoint();
        require(entry != nullptr, "failed to compile EVM kernel");
        auto const expected = (~uint256_t{7}) * (2 * transfers);
        auto const memory = EvmStackAllocator{0}.allocate();
        monad::vm::test::TestContext ctx;
        ctx->env.value.bytes[31] = 7;
        ctx->gas_remaining = 1'000'000'000'000LL;
        for (size_t i = 0; i < (measure ? warmup : 1); ++i) {
            entry(&*ctx, memory.get());
        }
        require(ctx->result.status == StatusCode::Success &&
                    load_le<uint256_t>(ctx->result.size) == expected,
                "benchmark checksum failed");
        if (measure) {
            auto const start = std::chrono::steady_clock::now();
            for (size_t i = 0; i < iterations; ++i) {
                entry(&*ctx, memory.get());
            }
            auto const elapsed = std::chrono::steady_clock::now() - start;
            require(ctx->result.status == StatusCode::Success &&
                        load_le<uint256_t>(ctx->result.size) == expected,
                    "post-timing checksum failed");
            std::cout << std::chrono::duration<double, std::nano>(elapsed).count() /
                             (iterations * transfers)
                      << '\n';
        }

    }
}

int main(int argc, char **argv)
try {
    if (argc == 2 && std::string_view{argv[1]} == "--benchmark") {
        benchmark(true);
        return EXIT_SUCCESS;
    }
    require(argc == 3, "usage: check_move {memory|extract} log-prefix");
    std::string_view const mode{argv[1]};
    require(mode == "memory" || mode == "extract", "invalid transfer mode");
    std::string const prefix{argv[2]};
    for (bool const full_avx : {false, true}) {
        for (bool const full_gpr : {false, true}) {
            auto const name = full_avx ? (full_gpr ? "full-both" : "full-avx")
                                       : (full_gpr ? "full-gpr" : "free");
            check_move(distinct, full_gpr, full_avx, mode == "extract",
                       prefix + "-" + name + ".asm");
            for (auto const &value :
                 {uint256_t{0}, ~uint256_t{0}, uint256_t{1} << 63,
                  uint256_t{1} << 127, uint256_t{1} << 191, uint256_t{1} << 255}) {
                check_move(value, full_gpr, full_avx, mode == "extract", "");
            }
            std::cout << "PASS " << name << " (7 inputs, all 4 words)\n";
        }
    }
    for (bool const full_avx : {false, true}) {
        for (auto const &value :
             {uint256_t{0}, distinct, uint256_t{1} << 127, uint256_t{1} << 255}) {
            check_clz(value, full_avx);
        }
    }
    std::cout << "PASS CLZ (8 inputs across free and full SIMD registers)\n";
    benchmark(false);
    std::cout << "PASS benchmark kernel checksum\n";
    return EXIT_SUCCESS;
}
catch (std::exception const &error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
}
