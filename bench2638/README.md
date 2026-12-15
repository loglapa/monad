# Monad #2638 restricted shift experiment

Run the bench/2638-real workflow on x86-64. It uses the same upstream
17f6513dd45d462c9bb66a1df1cba72711030214 tree for both binaries, applying
shift.patch only in the second build. The same regression.patch should
fail on the baseline and pass on the candidate.

Both builds count nonliteral SHL/SHR dispatches on stack-only AVX spills
at compile time. check_shift validates the counter against deliberately
spilled values and checks the executed result. A zero count for a contract
rules out execution of the changed path for any input on this compilation.
A positive count alone does not prove the changed path ran.

contracts.cpp executes getAmountOut twice on Uniswap, factory and WETH9 on
Uniswap V3, and decimals on USDT with slot 9 mocked. ABI words must match.
The eight extra ipsilon/evm-benchmarks programs are a compile coverage scan.
For timed contract calls inspect paired rounds in alternating order.
The synthetic shift benchmark is only a positive control. See the workflow
for the exact Docker environment, CPU affinity, inputs and revisions.
The first round also scans unique runtime bytecodes from SHA-512 pinned npm packages (including libraries, mocks and test contracts). These are compiled only, without installation.
