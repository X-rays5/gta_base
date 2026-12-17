# asjit

An AngelScript bytecode JIT. Translates script functions to x86-64 through [AsmJit](https://github.com/asmjit/asmjit) and hands back to the interpreter anything it cannot translate.

**Status: experimental.** See [Benchmarks](#benchmarks) for what it is and is not worth.

## How it works

asjit registers itself as an `asIJITCompilerV2`. The engine calls `NewFunction` once per script function, at the end of the module build that produced it; asjit compiles what it can and publishes an entry point through `SetJITFunction`. Everything declined stays interpreted.

The unit of translation is the basic block: a run beginning at an `asBC_JitEntry` and ending at the first instruction that either cannot be translated or ends the block. Blocks become native code; the code between them does not. That is what makes partial coverage correct rather than merely incomplete - an instruction the translator has no case for ends the block *before* itself, and the interpreter resumes somewhere it can resume from.

Bytecode is only modified once the whole function has compiled, so a failure part-way leaves the function running in the interpreter exactly as it was.

The prologue keeps three values in callee-saved registers:

| Register | Holds |
| --- | --- |
| `rbx` | the live `asSVMRegisters` |
| `r12` | `stackPointer`, as a byte address |
| `r13` | `stackFramePointer`, likewise |

`valueRegister`, `objectRegister` and `objectType` deliberately stay in memory: any instruction that falls back has to observe them there, so caching them natively would mean writing them back before every exit. `programPointer` is not held at all, and that is the win - inside a block the next instruction is a compile-time constant, so the interpreter's per-instruction dispatch disappears.

Calls are not reimplemented. Reaching a registered native means the platform's calling convention and a per-architecture argument shuffler, which is the one part of the engine that is not portable. The translation removes the dispatch *around* the call, so a run of native code no longer ends at every call.

One `JitCompiler` serves the whole process. That is what lets the menu's per-script engines share one pool of executable memory instead of churning pages per script.

## Opcode coverage

Of the 201 opcodes the VM's dispatch table can reach, **199 have a translation and 197 are on by default.** Every term in that sentence is counted against the engine's own `asBCInfo` table rather than asserted:

- 208 `asBCInfo` records, one of which is the `asBCINFO` macro's parameter list, leaving 207.
- 6 of those are metadata the engine consumes while finalizing a module and never dispatches - `Block`, `LABEL`, `LINE`, `ObjInfo`, `TryBlock`, `VarDecl` - leaving 201.
- 179 are cases in `emitter.cpp`, and 20 more are reached before it in `function_compiler.cpp`, which owns control flow, the calls and the two options below.
- The remaining 2 have no translation at all: `STR`, whose interpreter handler is `asASSERT(false)`, and `CALLBND`, which needs an `import` the menu never writes.

The two that are implemented but **off by default** are `asBC_RET` and `asBC_Thiscall1`. Both were written, run against the differential suite and found to agree with the interpreter; both cost more translated than handed back to the interpreter on measurement. They sit behind `Options::translate_returns` and `Options::translate_object_method_calls`, and nothing in the menu sets either. The test suite and the benchmark run under both configurations, so what is being claimed about them is "measured and turned off", not "never written".

## Using it

```cpp
engine->SetEngineProperty(asEP_INCLUDE_JIT_INSTRUCTIONS, true);  // the host's codegen policy
asjit::Attach(engine);                                           // before any module is built
```

`Attach` sets `asEP_JIT_INTERFACE_VERSION` itself, because that property and the registration are one decision: the engine picks which interface it calls from the property. `asEP_INCLUDE_JIT_INSTRUCTIONS` is *not* set by asjit - whether the optimizer emits `asBC_JitEntry` at all is the host engine's policy. Attaching to an engine built without it is not an error; the JIT simply never runs, since a function with no entry points is declined.

`Attach` has to come before the first module is built. The engine compiles a function the moment its module finishes building, so a script loaded before the attach is a script that misses out.

```cpp
asjit::Detach(engine);   // only if the engine outlives the decision to unregister
```

`Detach` hands back everything it compiled for that engine *before* taking the compiler away. A script function's destructor calls back into the engine's compiler whenever it still holds compiled code, without checking the pointer is there, so clearing the compiler first would turn a later module teardown into a null dereference. Not calling `Detach` leaks nothing: an engine shut down while still registered runs the same callbacks from its own destructor.

### Stats

`asjit::GetStats()` returns counters since process start:

| Field | Meaning |
| --- | --- |
| `functions_seen` / `compiled` / `declined` | Every function the engine offered, and what happened to it |
| `blocks_emitted` | Basic blocks turned into native code |
| `functions_cleaned` | Compiled functions the engine has thrown away |
| `instructions_translated` / `instructions_total` | Coverage over every function offered, including declined ones |
| `code_size` | Executable bytes emitted |
| `opcodes_walked` / `translated` / `unimplemented` | Per opcode byte, 256 entries |

The per-opcode arrays are what turn "this script is not faster" into a reason. The opcodes with the highest `walked - translated` are where the time is going, and `unimplemented` separates the two cases that look identical in that difference: an opcode the emitter has no case for is a gap to close, while one that was never handed over sits past the point where its block stopped and needs no work. Reported in descending order, this is usually one entry, and usually a call.

Zero `functions_compiled` means the JIT is doing nothing, which is otherwise indistinguishable from a JIT working perfectly.

## Building

asjit depends on nothing else in this repository, so it can be lifted into its own and consumed with `add_subdirectory` through CPM. It owns the AngelScript build (vendored at v2.38.0) and re-exports the engine headers, the add-ons and the engine library - which is how `menu_core` goes on seeing them.

Requires MSVC and C++23.

```bash
cmake -S . -B cmake-build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBASE_BUILD_TOOLS=OFF
cmake --build cmake-build-release --target asjit
```

AsmJit stays private to the library, so `asjit.hpp` includes no AsmJit header. `menu_core` already carries PolyHook's AsmJit 1.17 on its include path, and a second `asmjit/...` root reaching it would make every such include in the project ambiguous.

## Tests

```bash
ctest --test-dir cmake-build-release -R asjit --output-on-failure
```

103 tests in four suites, none of which need the game:

| Suite | Tests | What it does |
| --- | --- | --- |
| `differential_test` | 79 | Runs the same script twice, interpreted and compiled, and compares the output |
| `compiler_test` | 18 | Counters, entry points, options, attach/detach lifecycle, multi-engine sharing |
| `emitter_test` | 2 | Assembles individual instructions |
| `fuzz_test` | 4 | Runs generated programs through the differential oracle across configurations |

The differential suite is the one that matters. The expected output is never written by hand - the interpreter is the specification - because the risk with a JIT is a translation that is *nearly* right, and a hand-written expectation is only as trustworthy as the reading of the interpreter that produced it. Scripts are grouped by the instruction handlers they drive, so a failure names the part of the translator to look at.

The suite runs once under the menu's configuration and once with both `Options` flags on, so the two gated translations are covered even though nothing ships using them.

### Fuzzing

`asjit_fuzz` is a structural differential fuzzer. Each seed deterministically generates a typed AngelScript program exercising arithmetic, comparisons, branches, bounded loops, switches, conversions, globals, arrays, strings, script classes, handles, value types, optional funcdefs and guarded faults (`try`/`catch`). The program is built and run twice on engines that differ only in whether `asjit::Attach` was called, and the output, execution result, exception text and line-callback count are compared. The compiled arm must also have actually compiled and produced an entry point; a compile failure, crash, or divergence fails the run and prints the seed and script.

The bounded gtest cases run 200 seeds with `plain` plus a rotating alternate configuration, 30 seeds under all four configurations, and 40 seeds under the line-callback configuration. For longer sweeps and for saving a failing seed's script, use the standalone driver:

```bash
cmake --build cmake-build-release --target asjit_fuzz
cmake-build-release/asjit/fuzz/asjit_fuzz.exe --iterations 10000 --all-configs --out-dir .
cmake-build-release/asjit/fuzz/asjit_fuzz.exe --seed 12345 --iterations 1 --print-script
```

`--all-configs` checks `plain`, `linecb`, `noopt` and `fullcov` on every seed; without it, `plain` plus one rotated alternate is checked. A failing seed is reproducible from `--seed` alone. A long run of 3,000 seeds across all four configurations (12,000 differential checks) has completed clean.

## Benchmarks

`asjit_bench` measures whether the JIT is worth having, per workload class. It is built by default but is not registered with ctest: a timing run belongs to a human deciding something, not to CI, where the numbers would be noise from whatever else the runner was doing.

Every workload runs twice, on identically configured engines that differ only in whether `asjit::Attach` was called, and what is reported is the speedup. Each arm gets a fresh engine; the fastest of 7 timed runs is reported, with two warm-up runs in front. Both arms must print identical output and the compiled entry point must actually carry compiled code, or the run exits non-zero. Debug builds are refused at run time.

| Config | What changes |
| --- | --- |
| `plain` | Nothing - the menu's configuration |
| `linecb` | A line callback, so every statement is a hand-off point. The watchdog configuration, and the worst case |
| `intdiv` | Integer division is permitted, which makes the four integer division handlers reachable |
| `noopt` | The bytecode optimizer is off, so the translator is handed shapes the menu's engine never emits |
| `fullcov` | Both `Options` flags on - the two instructions handed back by default are translated instead |

```bash
cmake --build cmake-build-release --target asjit_bench
cmake-build-release/asjit/bench/asjit_bench.exe                    # full suite
cmake-build-release/asjit/bench/asjit_bench.exe --filter tick      # by substring
cmake-build-release/asjit/bench/asjit_bench.exe --reps 15 --csv    # more reps, machine-readable
```

### Summary

Full results - the 82-row table, environment, per-row timings and reading notes - are in [BENCHMARKS.md](BENCHMARKS.md).

The current run covered 82 rows over 63 workloads and 5 configurations, with exit status 0. Per row, the figures pool 22 timed repetitions per arm across two runs of the same binary (one 15-rep run and one 7-rep run), taking the fastest observed time for each arm. On the 63 `plain` rows the median speedup is **7.40x** and the range is **0.81x to 49.12x**; instruction coverage has a median of **93.3%** (82.9% to 97.4%); build cost is **+0.036 ms** median and **+0.095 ms** worst (median of the two per-run build deltas). Compute-heavy loops are the fast end (`cast_heavy` 49.12x, `nested_loop` 29.93x, `arith_int` 29.45x, `globals` 29.02x, `int64_arith` 28.53x, `arith_double` 28.46x, `many_locals` 26.90x, `bitwise_shift` 26.14x), call-heavy scripts sit around 1.7-2.9x, and `try_catch_throwing` is the row below parity at 0.81x. The line-callback configuration loses on all 11 rows (median 0.84x); the `fullcov` rows still justify leaving both `Options` flags off. The suite translated 197 distinct opcodes and handed over 2 (`RET`, `Thiscall1`).

The same [BENCHMARKS.md](BENCHMARKS.md) includes a side-by-side comparison against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit) (angelsea/MIR) on the same 63 workloads and AngelScript source: asjit is now faster on **27 of 60 comparable rows**, with a median **7.45x** versus angelsea's **6.21x**; angelsea still leads on native-call-heavy rows and some loop/float cases, while asjit wins on `cast_heavy`, `globals_compound`, `convert`, `compare_branch`, `short_circuit`, `pow_int`, `arith_float`, `arith_double` and others. Angelsea's output still diverges from the interpreter on `try_catch_throwing`, `convert_64` and `int_divide`; angelsea's eager compile cost is median 3.65 ms versus asjit's +0.036 ms.

The translator now caches the VM value register in a native register, promotes hot scalar frame variables and conversion temporaries into GPR and XMM registers (volatile registers first for leaf functions, then callee-saved with save/restore), promotes `this` and global-address pointers, embeds float/double constants RIP-relative, fuses comparisons into branches for integer and floating-point relations, folds constant shifts, arithmetic, bitwise ops, constant-divisor divisions/modulo and float/double immediates, uses LEA strength reduction, fuses member field accesses and global read-modify-write sequences, shares exit epilogues with flush-free returns, reserves the Win64 home area once per function, uses SIMD 16-byte moves for inline block copies and small inline zeroing, continues natively after compiled script calls and constructors, and direct-counts script-object references. An in-place post-compile bytecode pass threads jumps and removes adjacent dead stores using only the published API; no internal AngelScript headers are used. Translation reuses per-thread scratch buffers and devirtualizes compile-result hand-off to keep module build overhead low.

Ratios are meaningful within one run; absolute timings are not portable across rebuilds, because linking moves the interpreter's code. See [BENCHMARKS.md](BENCHMARKS.md) for the full note.

## Layout

| Path | |
| --- | --- |
| `src/asjit.hpp` | The only header a consumer needs. Free of AsmJit by design |
| `src/abi.hpp` | The register plan and the offsets into `asSVMRegisters`, asserted against the vendored SDK's own layout |
| `src/bytecode.hpp` | An instruction as the interpreter sees it, over the engine's own argument macros |
| `src/emitter.cpp` | The instruction translations - one large switch, one case per opcode |
| `src/function_compiler.cpp` | Control flow, block boundaries, register promotion, calls, and the two `Options` |
| `src/bytecode_optimizer.cpp` | Post-compile in-place bytecode peepholes and jump threading |
| `src/runtime.cpp` | The parts of the VM that emitted code calls back into |
| `src/jit_compiler.cpp` | The `asIJITCompilerV2` the engine calls, and the code it owns |
| `support/` | The one definition of a correctly configured engine, shared by the tests and the benchmark |
| `fuzz/` | The structural differential fuzzer library and `asjit_fuzz` driver |
| `test/` | The differential, compiler, emitter and fuzz suites |
| `bench/` | The workloads and the comparison harness |
| `BENCHMARKS.md` | Full benchmark results and reading notes |
| `INTERNAL_HEADER_OPPORTUNITIES.md` | Larger optimizations that would require internal AngelScript headers |
