# asjit

An AngelScript bytecode JIT. Translates script functions to x86-64 through [AsmJit](https://github.com/asmjit/asmjit) and hands back to the interpreter anything it cannot translate.

**Status: experimental.** See [Benchmarks](#benchmarks) for what it is and is not worth.

## How it works

asjit registers itself as an `asIJITCompilerV2`. The engine calls `NewFunction` once per script function, at the end of the module build that produced it; asjit compiles what it can and publishes an entry point through `SetJITFunction`. Everything declined stays interpreted.

The unit of translation is the basic block: a run beginning at an `asBC_JitEntry` and ending at the first instruction that either cannot be translated or ends the block. Blocks become native code; the code between them does not. That is what makes partial coverage correct rather than merely incomplete - an instruction the translator has no case for ends the block *before* itself, and the interpreter resumes somewhere it can resume from.

Before translation, a length-changing whole-function bytecode pass rewrites each module function using the engine's internal headers: eligible scalar script functions are inlined at their call sites and canonical counted loops are unrolled 4x (keeping the original statement/loop `SUSPEND` points so line-callback and suspension behaviour is unchanged), then a CFG pass coalesces copies, removes dead stores and threads jumps. Rewriting duplicates or removes instructions that own engine references (called functions, object types, globals and string constants), so a reference synchronizer rebalances those counts against the pre-pass bytecode; without it engine shutdown double-releases them. The translated code is published only after the whole function compiles; a translation failure leaves the rewritten function running in the interpreter with the same observable behaviour. Host CPU features are read from asmjit's CPUID detection (for example AVX/VEX scalar arithmetic is emitted only when available), so no extra CPU feature dependency is needed.

The prologue keeps three values in callee-saved registers:

| Register | Holds |
| --- | --- |
| `rbx` | the live `asSVMRegisters` |
| `r12` | `stackPointer`, as a byte address |
| `r13` | `stackFramePointer`, likewise |

`valueRegister`, `objectRegister` and `objectType` deliberately stay in memory: any instruction that falls back has to observe them there, so caching them natively would mean writing them back before every exit. `programPointer` is not held at all, and that is the win - inside a block the next instruction is a compile-time constant, so the interpreter's per-instruction dispatch disappears.

Calls into registered natives for fixed signatures the Win64 ABI expresses directly are marshalled inline (`CALLSYS` and `Thiscall1`) through a guarded call that wraps the engine's `CallX64` in a C++ `try/catch`, so C++ exceptions from natives are converted exactly as `CallSystemFunction` does. Generic, variadic, object-by-value and hidden-return signatures still go through the engine's `CallSystemFunction`. Script calls and virtual method calls push their call frames inline and enter the callee's JIT entry natively, and `RET` pops the VM call stack inline.

One `JitCompiler` serves the whole process, so multiple engines share one pool of executable memory instead of churning pages per engine.

## Opcode coverage

Of the 201 opcodes the VM's dispatch table can reach, **199 have a translation and all 199 are on by default.** Every term in that sentence is counted against the engine's own `asBCInfo` table rather than asserted:

- 208 `asBCInfo` records, one of which is the `asBCINFO` macro's parameter list, leaving 207.
- 6 of those are metadata the engine consumes while finalizing a module and never dispatches - `Block`, `LABEL`, `LINE`, `ObjInfo`, `TryBlock`, `VarDecl` - leaving 201.
- 179 are cases in `emitter.cpp`, and 20 more are reached before it in `function_compiler.cpp`, which owns control flow, the calls and the two options below.
- The remaining 2 have no translation at all: `STR`, whose interpreter handler is `asASSERT(false)`, and `CALLBND`, which needs an `import` the menu never writes.

All 199 translated opcodes, including `asBC_RET` and `asBC_Thiscall1`, are enabled by default. Those two sit behind `Options::translate_returns` and `Options::translate_object_method_calls` so they can still be disabled for measurement; with the internal engine headers now available, the return is popped inline and the pointer-returning method call uses direct host-call marshalling, so both are faster translated than handed back.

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

109 tests in four suites, none of which need the game:

| Suite | Tests | What it does |
| --- | --- | --- |
| `differential_test` | 83 | Runs the same script twice, interpreted and compiled, and compares the output |
| `compiler_test` | 20 | Counters, entry points, options, attach/detach lifecycle, multi-engine sharing, native suspend and C++ exception conversion |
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

`--all-configs` checks `plain`, `linecb`, `noopt` and `fullcov` on every seed; without it, `plain` plus one rotated alternate is checked. A failing seed is reproducible from `--seed` alone. A long run of 3,000 seeds across all four configurations (12,000 differential checks) has completed clean. GitHub CI runs a Release sweep of `asjit_fuzz` (1,000 seeds, all four configs) on every push and pull request, in addition to the bounded fuzz tests inside `asjit_test`.

## Benchmarks

`asjit_bench` measures whether the JIT is worth having, per workload class. It is built by default but is not registered with ctest: a timing run belongs to a human deciding something, not to CI, where the numbers would be noise from whatever else the runner was doing.

Every workload runs twice, on identically configured engines that differ only in whether `asjit::Attach` was called, and what is reported is the speedup. Each arm gets a fresh engine; the fastest of 7 timed runs is reported, with two warm-up runs in front. Both arms must print identical output and the compiled entry point must actually carry compiled code, or the run exits non-zero. Debug builds are refused at run time.

| Config | What changes |
| --- | --- |
| `plain` | Nothing - the menu's configuration |
| `linecb` | A line callback, so every statement is a hand-off point. The watchdog configuration, and the worst case |
| `intdiv` | Integer division is permitted, which makes the four integer division handlers reachable |
| `noopt` | The bytecode optimizer is off, so the translator is handed shapes the menu's engine never emits |
| `fullcov` | The full-coverage variant; both `Options` flags are on by default now, so it runs the same menu configuration |

```bash
cmake --build cmake-build-release --target asjit_bench
cmake-build-release/asjit/bench/asjit_bench.exe                    # full suite
cmake-build-release/asjit/bench/asjit_bench.exe --filter tick      # by substring
cmake-build-release/asjit/bench/asjit_bench.exe --reps 15 --csv    # more reps, machine-readable
cmake --build cmake-build-release --target asjit_native_bench
cmake-build-release/asjit/bench/asjit_native_bench.exe --reps 5 --csv  # native C++ reference arm
```

### Summary

Full results - the 82-row table, environment, per-row timings and reading notes - are in [BENCHMARKS.md](BENCHMARKS.md).

The current run covered 82 rows over 63 workloads and 5 configurations, with exit status 0, using one clean `asjit_bench --reps 5 --csv` run (fastest of 5 timed runs per arm, two warm-ups). On the 63 `plain` rows the median speedup is **10.62x** and the range is **1.16x to 57.95x**; instruction coverage has a median of **98.1%** (91.4% to 99.9%); build cost is **+0.160 ms** median and **+1.010 ms** worst. Every plain row is above parity. Compute-heavy loops are the fast end (`nested_loop` 57.95x, `cast_heavy` 56.41x, `try_catch` 56.12x, `by_reference` 54.20x, `many_locals` 50.04x, `do_while_break` 48.36x, `globals` 46.09x, `arith_int` 41.79x, `wide_globals` 35.72x), and call-heavy rows are driven by the internal-header passes and whole-function rewrites: `script_calls` 23.14x, `delegate_call` 3.82x, `handle_guards` 4.08x, `native_calls` 12.67x (1.87x on the pre-header build), `tick_spawn_vehicle` 9.94x (1.31x), `tick_with_state` 6.63x (2.13x), `script_object_loop` 1.68x, `try_catch_throwing` 1.59x (was 0.81x), and `recursion` 3.61x. The line-callback configuration has a median of **1.64x** (range 1.23x to 3.54x; every line-callback row is above parity). Both `Options` flags are on by default, so the shipped configuration translates all 199 implemented opcodes; the suite reports no untranslated opcode that a row produces.

The same [BENCHMARKS.md](BENCHMARKS.md) includes a side-by-side comparison against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit) (angelsea/MIR) on the same 63 workloads and AngelScript source: asjit is faster on **47 of 60 comparable rows**, with a median **13.49x** versus angelsea's **5.88x**; angelsea still leads on a few loop/native-call rows and some cases where its line-cue/suspend/exception shortcuts differ. Angelsea's output still diverges from the interpreter on `try_catch_throwing`, `convert_64` and `int_divide`; angelsea's eager compile cost is median 3.77 ms versus asjit's +0.160 ms. A third arm, `asjit_native_bench`, provides hand-written native C++ translations of a representative subset of the workloads; its table in `BENCHMARKS.md` shows the remaining gap to native C++ (large on rows dominated by script object/call/delegate runtime work, narrow on tight numeric loops).

The translator caches the VM value register in a native register, promotes hot scalar frame variables and conversion temporaries into GPR and XMM registers (volatile registers first for leaf functions, then callee-saved with save/restore), promotes `this` and global-address pointers, embeds float/double constants RIP-relative, fuses comparisons into branches for integer and floating-point relations, folds constant shifts, arithmetic, bitwise ops and integer identities, constant-divisor divisions/modulo and float/double immediates, emits three-operand VEX scalar arithmetic when asmjit's CPUID detection reports AVX, uses LEA strength reduction, fuses member field accesses and global read-modify-write sequences, shares exit epilogues with flush-free returns, reserves the Win64 home area once per function, uses SIMD 16-byte moves for inline block copies and small inline zeroing, and direct-counts script-object references. With the internal headers now used, it also rewrites functions before translation (inlining scalar and reference-parameter functions and unrolling canonical counted loops as well as branch-carrying and unconditional-back-edge loops 4x while preserving callback points), marshals fixed-signature system calls (`CALLSYS`, `Thiscall1`) directly onto the Win64 ABI through an exception-guarded helper with fused integer and floating-point argument loads, builds script and virtual-method call frames inline and enters callee JIT entries natively, fast-paths `CallPtr` for both script function pointers and bound delegates, gates heap-variable clearing on a per-function metadata byte, pops `RET` frames inline, runs `SUSPEND`/line-callback/suspension logic against the context state directly with strict and fast block variants, inlines the common script-object addref/release fast path and last-reference destruction for simple script classes, and fast-paths constructor frame setup. A CFG-aware bytecode pass coalesces copies, removes dead stores and threads jumps; reference counts are synchronized after rewriting. Translation reuses per-thread scratch buffers and devirtualizes compile-result hand-off to keep module build overhead low.

Ratios are meaningful within one run; absolute timings are not portable across rebuilds, because linking moves the interpreter's code. See [BENCHMARKS.md](BENCHMARKS.md) for the full note.

## Layout

| Path | |
| --- | --- |
| `src/asjit.hpp` | The only header a consumer needs. Free of AsmJit by design |
| `src/abi.hpp` | The register plan and the offsets into `asSVMRegisters`, asserted against the vendored SDK's own layout |
| `src/script_object_layout.hpp` | Offsets into `asCScriptObject` for inline script-object reference counting and simple last-reference destruction |
| `src/native_call_wrapper.cpp` | Non-inlined wrapper around the engine's `CallX64` so `/EHsc` keeps the catch frame active, plus fast native-call guards |
| `src/bytecode_transformer.cpp` | Length-changing whole-function bytecode passes (inlining, loop unrolling) and bytecode reference rebalancing |
| `src/bytecode.hpp` | An instruction as the interpreter sees it, over the engine's own argument macros |
| `src/emitter.cpp` | The instruction translations - one large switch, one case per opcode |
| `src/function_compiler.cpp` | Control flow, block boundaries, promotion, calls, and the two `Options` |
| `src/bytecode_optimizer.cpp` | CFG liveness, copy coalescing, dead-store elimination, peepholes and jump threading |
| `bench/src/native_workloads.cpp` | Hand-written native C++ translations used by `asjit_native_bench` |
| `src/runtime.cpp` | The parts of the VM that emitted code calls back into |
| `src/jit_compiler.cpp` | The `asIJITCompilerV2` the engine calls, and the code it owns |
| `support/` | The one definition of a correctly configured engine, shared by the tests and the benchmark |
| `fuzz/` | The structural differential fuzzer library and `asjit_fuzz` driver |
| `test/` | The differential, compiler, emitter and fuzz suites |
| `bench/` | The workloads and the comparison harness |
| `BENCHMARKS.md` | Full benchmark results and reading notes |
| `INTERNAL_HEADER_OPPORTUNITIES.md` | Larger optimizations that would require internal AngelScript headers |
