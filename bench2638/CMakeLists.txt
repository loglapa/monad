cmake_minimum_required(VERSION 3.30)
project(monad_2638_verify LANGUAGES C CXX ASM)
set(THIRD_PARTY_DIR "${CATEGORY_MAIN_DIR}/third_party")
include("${CATEGORY_MAIN_DIR}/cmake/compile_options.cmake")
find_package(TBB REQUIRED)
set(ASMJIT_STATIC ON)
add_subdirectory("${THIRD_PARTY_DIR}/asmjit" asmjit SYSTEM)
add_subdirectory("${THIRD_PARTY_DIR}/quill" quill SYSTEM)
set(core "${CATEGORY_MAIN_DIR}/category/core")
set(crypto "${CATEGORY_MAIN_DIR}/category/crypto")
add_library(monad_core STATIC
    "${core}/assert.c" "${core}/backtrace.cpp" "${core}/hex.cpp"
    "${core}/log.cpp" "${core}/monad_exception.cpp" "${core}/seeded_fast_hash.cpp"
    "${crypto}/keccak.c" "${crypto}/keccak_impl.S")
monad_compile_options(monad_core)
target_include_directories(monad_core PUBLIC "${CATEGORY_MAIN_DIR}")
target_include_directories(monad_core SYSTEM PUBLIC
    "${THIRD_PARTY_DIR}/intx/include"
    "${THIRD_PARTY_DIR}/komihash"
    "${THIRD_PARTY_DIR}/cthash/include"
    "${THIRD_PARTY_DIR}/magic_enum/include"
    "${THIRD_PARTY_DIR}/unordered_dense/include"
    "${THIRD_PARTY_DIR}/evmc/include"
    "${THIRD_PARTY_DIR}/openssl")
target_link_libraries(monad_core PUBLIC quill::quill TBB::tbb)
foreach(component evm runtime utils interpreter compiler)
    add_subdirectory("${CATEGORY_MAIN_DIR}/category/vm/${component}" "${component}")
endforeach()

find_package(GTest REQUIRED)
add_executable(emitter_tests
    "${CATEGORY_MAIN_DIR}/test/vm/unit/emitter_tests.cpp"
    "${CATEGORY_MAIN_DIR}/test/vm/unit/test_params.cpp")
add_executable(check_shift check_shift.cpp)
add_executable(contracts contracts.cpp)
foreach(target emitter_tests check_shift contracts)
    monad_compile_options(${target})
    target_link_libraries(${target} PRIVATE
        monad-vm-compiler monad-vm-interpreter monad-vm-runtime
        monad-vm-utils monad-vm-evm monad_core)
endforeach()
target_link_libraries(emitter_tests PRIVATE GTest::gtest_main)
