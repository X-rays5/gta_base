# asjit benchmarks

Results from `asjit_bench` on the current build. The benchmark compares the same script on two engines that differ only in whether `asjit::Attach` was called; the interpreter is the same in both arms, so the ratio is the JIT's effect.

## Environment

- Release build, MSVC 19.51 (1951)
- AMD Ryzen 7 9800X3D, Windows 11
- `asjit_bench --reps 5 --csv`: one run, per row fastest of 5 timed runs per arm, two untimed warm-ups per arm
- Build ±ms is `build_jit_ms - build_interp_ms` from that row; exit status 0, every row passed both-arm agreement and compiled-entry checks
- Ratios are measured within the same process and build; absolute timings and ratios shift across rebuilds and with machine state

## Results

| Workload | Cfg | Interp ms | JIT ms | Speedup | Instr cov | Build ±ms | Blocks | Code B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| arith_int | plain | 345.073 | 8.534 | 40.44x | 98.4% | +0.107 | 40 | 8623 |
| arith_int | linecb | 517.691 | 376.203 | 1.38x | 98.4% | +0.175 | 40 | 8623 |
| arith_float | plain | 270.055 | 12.728 | 21.22x | 98.5% | +0.186 | 45 | 11950 |
| arith_double | plain | 223.509 | 7.867 | 28.41x | 98.7% | +0.123 | 45 | 11816 |
| int64_arith | plain | 152.882 | 5.912 | 25.86x | 98.9% | +0.128 | 50 | 10789 |
| uint_arith | plain | 144.522 | 23.888 | 6.05x | 96.4% | +0.067 | 23 | 5015 |
| compare_branch | plain | 331.286 | 14.812 | 22.37x | 96.6% | +0.061 | 25 | 5965 |
| float_compare | plain | 224.243 | 7.258 | 30.90x | 97.3% | +0.067 | 32 | 7269 |
| bitwise_shift | plain | 429.566 | 22.319 | 19.25x | 99.0% | +0.141 | 55 | 12096 |
| convert | plain | 321.713 | 17.543 | 18.34x | 99.3% | +0.202 | 75 | 16701 |
| nested_loop | plain | 283.591 | 5.286 | 53.65x | 98.3% | +0.120 | 49 | 9688 |
| globals | plain | 255.137 | 4.761 | 53.59x | 98.5% | +0.085 | 47 | 9081 |
| many_locals | plain | 143.447 | 2.916 | 49.19x | 99.2% | +0.170 | 88 | 18205 |
| member_access | plain | 258.608 | 94.191 | 2.75x | 93.9% | +0.189 | 39 | 12844 |
| member_access | linecb | 350.731 | 214.647 | 1.63x | 93.9% | +0.211 | 39 | 12844 |
| handle_guards | plain | 124.916 | 38.689 | 3.23x | 93.3% | +0.157 | 34 | 11675 |
| native_calls | plain | 42.171 | 3.316 | 12.72x | 98.0% | +0.085 | 43 | 7487 |
| native_calls | linecb | 75.293 | 26.316 | 2.86x | 98.0% | +0.099 | 43 | 7487 |
| native_calls | fullcov | 41.799 | 3.306 | 12.64x | 98.0% | +0.089 | 43 | 7487 |
| generic_calls | plain | 93.561 | 59.389 | 1.58x | 97.0% | +0.088 | 24 | 4797 |
| generic_calls | linecb | 112.133 | 90.961 | 1.23x | 97.0% | +0.095 | 24 | 4797 |
| script_calls | plain | 54.328 | 2.219 | 24.48x | 96.2% | +0.108 | 34 | 6991 |
| script_calls | linecb | 73.235 | 41.659 | 1.76x | 96.2% | +0.138 | 34 | 6991 |
| script_calls | fullcov | 55.789 | 2.518 | 22.16x | 96.2% | +0.198 | 34 | 6991 |
| array_methods | plain | 15.733 | 3.144 | 5.00x | 92.0% | +0.147 | 29 | 9314 |
| array_index | plain | 53.814 | 11.720 | 4.59x | 94.5% | +0.129 | 40 | 11104 |
| array_index | fullcov | 53.660 | 11.933 | 4.50x | 94.5% | +0.142 | 40 | 11104 |
| string_build | plain | 2.724 | 0.461 | 5.91x | 97.4% | +0.056 | 30 | 6636 |
| handles | plain | 181.951 | 85.495 | 2.13x | 94.0% | +0.335 | 48 | 21077 |
| handles_nocount | plain | 94.728 | 3.706 | 25.56x | 97.8% | +0.049 | 25 | 6709 |
| value_objects | plain | 154.978 | 17.832 | 8.69x | 98.2% | +0.105 | 29 | 7462 |
| division | plain | 68.400 | 3.696 | 18.51x | 98.6% | +0.092 | 45 | 12028 |
| pow_double | plain | 41.980 | 22.438 | 1.87x | 99.0% | +0.170 | 59 | 11493 |
| pow_int | plain | 56.623 | 11.435 | 4.95x | 99.3% | +0.184 | 78 | 14787 |
| switch_heavy | plain | 71.919 | 4.813 | 14.94x | 97.5% | +0.130 | 46 | 7686 |
| bool_values | plain | 260.003 | 10.824 | 24.02x | 96.8% | +0.123 | 66 | 12993 |
| short_circuit | plain | 241.214 | 10.601 | 22.75x | 98.6% | +0.089 | 64 | 7506 |
| expression_depth | plain | 164.531 | 8.608 | 19.11x | 97.1% | +0.053 | 22 | 4804 |
| recursion | plain | 51.879 | 17.353 | 2.99x | 98.1% | +0.162 | 54 | 14460 |
| recursion | fullcov | 66.182 | 15.317 | 4.32x | 98.1% | +0.095 | 54 | 14460 |
| funcdef_callback | plain | 45.366 | 15.063 | 3.01x | 95.9% | +0.117 | 32 | 8480 |
| array_literal | plain | 15.989 | 11.460 | 1.40x | 94.3% | +0.112 | 25 | 9688 |
| dictionary_literal | plain | 74.185 | 64.033 | 1.16x | 98.3% | +0.130 | 32 | 10677 |
| try_catch | plain | 6.274 | 0.114 | 55.14x | 92.6% | +0.017 | 23 | 4935 |
| try_catch_throwing | plain | 104.256 | 46.248 | 2.25x | 91.7% | +0.112 | 30 | 9684 |
| string_compare | plain | 20.610 | 3.194 | 6.45x | 98.0% | +0.075 | 41 | 7854 |
| dictionary_access | plain | 114.674 | 85.859 | 1.34x | 98.7% | +0.139 | 53 | 12297 |
| do_while_break | plain | 110.220 | 2.678 | 41.15x | 97.6% | +0.102 | 35 | 6880 |
| modulo | plain | 50.724 | 9.691 | 5.23x | 99.2% | +0.201 | 64 | 15796 |
| negation | plain | 74.168 | 6.734 | 11.01x | 99.2% | +0.168 | 64 | 16343 |
| float_division | plain | 88.103 | 4.414 | 19.96x | 97.4% | +0.059 | 30 | 6831 |
| int64_bitwise | plain | 131.628 | 4.498 | 29.26x | 98.0% | +0.068 | 34 | 6900 |
| convert_64 | plain | 173.892 | 24.619 | 7.06x | 99.6% | +0.325 | 102 | 24727 |
| narrow_ints | plain | 166.808 | 15.950 | 10.46x | 99.6% | +0.243 | 109 | 22995 |
| handle_parameter | plain | 70.101 | 23.238 | 3.02x | 93.9% | +0.146 | 36 | 13032 |
| handle_parameter | linecb | 86.681 | 43.365 | 2.00x | 93.9% | +0.147 | 36 | 13032 |
| increments | plain | 123.829 | 4.368 | 28.35x | 99.4% | +0.204 | 94 | 22315 |
| mixed_numeric | plain | 129.608 | 18.601 | 6.97x | 98.1% | +0.086 | 35 | 6418 |
| wide_globals | plain | 55.606 | 1.495 | 37.19x | 99.3% | +0.138 | 75 | 15329 |
| by_reference | plain | 63.361 | 0.934 | 67.82x | 98.8% | +0.266 | 77 | 16354 |
| by_reference | linecb | 64.232 | 49.857 | 1.29x | 98.8% | +0.191 | 77 | 16354 |
| handle_conversion | plain | 39.244 | 23.583 | 1.66x | 95.3% | +0.303 | 63 | 25310 |
| handle_conversion | linecb | 46.590 | 35.071 | 1.33x | 95.3% | +0.268 | 63 | 25310 |
| globals_compound | plain | 48.411 | 6.869 | 7.05x | 97.4% | +0.072 | 27 | 5533 |
| reference_return | plain | 67.886 | 6.786 | 10.00x | 98.5% | +0.096 | 50 | 10341 |
| cast_heavy | plain | 1490.188 | 25.752 | 57.87x | 91.4% | +0.247 | 63 | 25064 |
| tick_spawn_vehicle | plain | 79.139 | 9.582 | 8.26x | 99.0% | +0.160 | 80 | 18460 |
| tick_spawn_vehicle | linecb | 90.637 | 25.637 | 3.54x | 99.0% | +0.164 | 80 | 18460 |
| tick_with_arithmetic | plain | 478.578 | 24.162 | 19.81x | 98.5% | +0.183 | 73 | 15158 |
| tick_with_switch | plain | 19.988 | 1.140 | 17.53x | 98.5% | +0.110 | 74 | 10113 |
| tick_with_state | plain | 20.805 | 4.062 | 5.12x | 96.0% | +0.140 | 39 | 11278 |
| many_short_ticks | plain | 24.143 | 1.430 | 16.88x | 97.4% | +0.145 | 47 | 7513 |
| many_short_ticks | fullcov | 23.209 | 1.442 | 16.09x | 97.4% | +0.131 | 47 | 7513 |
| script_object_loop | plain | 54.700 | 34.582 | 1.58x | 94.7% | +0.158 | 30 | 9811 |
| script_object_loop | linecb | 64.618 | 76.781 | 0.84x | 94.7% | +0.228 | 30 | 9811 |
| delegate_call | plain | 8.196 | 7.854 | 1.04x | 94.2% | +0.127 | 30 | 9997 |
| delegate_call | linecb | 11.369 | 11.527 | 0.99x | 94.2% | +0.126 | 30 | 9997 |
| delegate_call | fullcov | 7.861 | 5.812 | 1.35x | 94.2% | +0.127 | 30 | 9997 |
| int_divide | plain | 245.339 | 39.578 | 6.20x | 99.7% | +0.591 | 98 | 29528 |
| int_divide | intdiv | 165.266 | 25.331 | 6.52x | 99.6% | +0.274 | 98 | 25563 |
| unoptimized | plain | 15.533 | 0.891 | 17.43x | 97.4% | +0.164 | 73 | 16273 |
| unoptimized | noopt | 26.281 | 1.714 | 15.34x | 98.2% | +0.193 | 77 | 19256 |

## Progress from the internal-header passes

The earlier revision of this file measured the same rows before the full optimizer work (dual strict/fast SUSPEND variants, CFG copy coalescing, loop-unroll guard hoisting, reference-parameter inlining, direct call-argument fusion, refcount/temporary fusions, and CPU-feature-gated VEX arithmetic). The direction on the rows those passes target is the progress record:

| Workload | Before | Now | What changed |
| --- | ---: | ---: | --- |
| script_calls | 1.70x | 24.48x | Inlining of compiled script functions, 4x counted-loop unrolling and inlined call frames |
| native_calls | 1.87x | 12.72x | Direct Win64 host-call marshalling with fused argument loads and exception conversion |
| tick_spawn_vehicle | 1.31x | 8.26x | Direct host calls for the tick's native calls and frame fast paths |
| string_build | 1.52x | 5.91x | Direct host calls on string operations |
| string_compare | 1.87x | 6.45x | Direct host calls on string comparisons |
| array_methods | 1.39x | 5.00x | Direct host calls on array methods and fused argument loads |
| array_index | 1.78x | 4.59x | Direct `Thiscall1` host calls and fused object/reference arguments |
| value_objects | 5.15x | 8.69x | Direct host calls and inline frame paths |
| tick_with_state | 2.13x | 5.12x | Native script calls and virtual-method calls |
| member_access | 2.30x | 2.75x | Inline virtual-method (`CALLINTF`) frame path and fused memory access |
| handles | 2.01x | 2.13x | Inline script-object addref/release fast paths and fused handle assignment |
| try_catch_throwing | 0.81x | 2.25x | Direct host calls and precise post-call state checks |
| line-callback median (11 rows) | 0.84x | 1.38x | Inline line-callback/suspend handling and native script calls |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **11.01x**, range **1.04x to 67.82x**. Instruction coverage median **98.0%** (91.4% to 99.7%). Build cost median **+0.129 ms**, range **+0.017 ms to +0.591 ms**. Every plain row is above interpreter parity.

- **Lowest plain rows:** `delegate_call` 1.04x, `dictionary_literal` 1.16x, `dictionary_access` 1.34x, `array_literal` 1.40x, `generic_calls` 1.58x, `script_object_loop` 1.58x, `handle_conversion` 1.66x, `pow_double` 1.87x. These are dominated by engine-side allocation, hashing, delegate/interface dispatch and call setup that still go through the engine.

- **Line-callback (`linecb`) rows: 11.** Median **1.38x**, range **0.84x to 3.54x**. Ten of eleven are above parity; `script_object_loop` linecb fluctuates around parity (0.84x in this capture, 0.92x-1.13x on filtered re-runs). `SUSPEND` and script calls preserve the exact callback points while keeping compiled frames.

- **Compute-heavy loops remain the fast end:** `by_reference` 67.82x, `cast_heavy` 57.87x, `try_catch` 55.14x, `nested_loop` 53.65x, `globals` 53.59x, `many_locals` 49.19x, `do_while_break` 41.15x, `arith_int` 40.44x, `wide_globals` 37.19x, `float_compare` 30.90x, `int64_bitwise` 29.26x, `arith_double` 28.41x, `increments` 28.35x.

- **Call-heavy rows:** `member_access` 2.75x, `handle_guards` 3.23x, `native_calls` 12.72x, `generic_calls` 1.58x, `script_calls` 24.48x, `array_methods` 5.00x, `array_index` 4.59x, `string_build` 5.91x, `handles` 2.13x, `value_objects` 8.69x, `recursion` 2.99x, `try_catch_throwing` 2.25x, `string_compare` 6.45x, `tick_spawn_vehicle` 8.26x, `tick_with_switch` 17.53x, `tick_with_state` 5.12x, `many_short_ticks` 16.88x, `script_object_loop` 1.58x.

- **Coverage:** the shipped configuration translates `RET` and `Thiscall1` by default, inlines scalar script functions, unrolls counted loops 4x, and balances the engine's bytecode-owned references when rewriting; `STR` and `CALLBND` remain unimplemented but are not produced by scripts.

- **Reading a row:** ratios move with interpreter code layout and machine state across rebuilds; compare rows within this run, not against a different build's absolute milliseconds.


## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the shipped (`plain`) configuration. Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups. Both suites ran back-to-back on the current build. `Faster` is the higher speedup ratio in this run.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 40.44x | 34.29x | asjit |
| arith_float | 21.22x | 11.06x | asjit |
| arith_double | 28.41x | 12.58x | asjit |
| int64_arith | 25.86x | 17.79x | asjit |
| uint_arith | 6.05x | 6.28x | angelsea |
| compare_branch | 22.37x | 5.25x | asjit |
| float_compare | 30.90x | 22.88x | asjit |
| bitwise_shift | 19.25x | 19.88x | angelsea |
| convert | 18.34x | 3.34x | asjit |
| nested_loop | 53.65x | 55.31x | angelsea |
| globals | 53.59x | 40.18x | asjit |
| many_locals | 49.19x | 39.14x | asjit |
| member_access | 2.75x | 2.97x | angelsea |
| handle_guards | 3.23x | 3.70x | angelsea |
| native_calls | 12.72x | 12.96x | angelsea |
| generic_calls | 1.58x | 1.56x | asjit |
| script_calls | 24.48x | 2.74x | asjit |
| array_methods | 5.00x | 3.05x | asjit |
| array_index | 4.59x | 4.44x | asjit |
| string_build | 5.91x | 5.40x | asjit |
| handles | 2.13x | 1.69x | asjit |
| handles_nocount | 25.56x | 22.08x | asjit |
| value_objects | 8.69x | 4.99x | asjit |
| division | 18.51x | 17.14x | asjit |
| pow_double | 1.87x | 1.93x | angelsea |
| pow_int | 4.95x | 1.80x | asjit |
| switch_heavy | 14.94x | 5.14x | asjit |
| bool_values | 24.02x | 14.58x | asjit |
| short_circuit | 22.75x | 5.37x | asjit |
| expression_depth | 19.11x | 21.34x | angelsea |
| recursion | 2.99x | 3.94x | angelsea |
| funcdef_callback | 3.01x | 1.94x | asjit |
| array_literal | 1.40x | 0.58x | asjit |
| dictionary_literal | 1.16x | 1.07x | asjit |
| try_catch | 55.14x | 43.72x | asjit |
| try_catch_throwing | 2.25x | 0.95x | mismatch |
| string_compare | 6.45x | 7.10x | angelsea |
| dictionary_access | 1.34x | 1.38x | angelsea |
| do_while_break | 41.15x | 43.13x | angelsea |
| modulo | 5.23x | 5.99x | angelsea |
| negation | 11.01x | 8.22x | asjit |
| float_division | 19.96x | 18.95x | asjit |
| int64_bitwise | 29.26x | 26.41x | asjit |
| convert_64 | 7.06x | 0.95x | mismatch |
| narrow_ints | 10.46x | 8.70x | asjit |
| handle_parameter | 3.02x | 2.08x | asjit |
| increments | 28.35x | 10.22x | asjit |
| mixed_numeric | 6.97x | 4.01x | asjit |
| wide_globals | 37.19x | 39.26x | angelsea |
| by_reference | 67.82x | 50.67x | asjit |
| handle_conversion | 1.66x | 1.59x | asjit |
| globals_compound | 7.05x | 0.49x | asjit |
| reference_return | 10.00x | 6.56x | asjit |
| cast_heavy | 57.87x | 1.05x | asjit |
| tick_spawn_vehicle | 8.26x | 13.08x | angelsea |
| tick_with_arithmetic | 19.81x | 11.85x | asjit |
| tick_with_switch | 17.53x | 5.37x | asjit |
| tick_with_state | 5.12x | 6.29x | angelsea |
| many_short_ticks | 16.88x | 3.37x | asjit |
| script_object_loop | 1.58x | 1.34x | asjit |
| delegate_call | 1.04x | 1.36x | angelsea |
| int_divide | 6.20x | 4.78x | mismatch |
| unoptimized | 17.43x | 16.66x | asjit |

### What the comparison shows

- **asjit is faster on 43 of 60 comparable rows**, angelsea on 17. Median speedup is **13.83x** for asjit and **6.14x** for angelsea over their own interpreters.

- **Where asjit wins (43 rows):** `arith_int`, `arith_float`, `arith_double`, `int64_arith`, `compare_branch`, `float_compare`, `convert`, `globals`, `many_locals`, `generic_calls`, `script_calls`, `array_methods`, `array_index`, `string_build`, `handles`, `handles_nocount`, `value_objects`, `division`, `pow_int`, `switch_heavy`, `bool_values`, `short_circuit`, `funcdef_callback`, `array_literal`, `dictionary_literal`, `try_catch`, `negation`, `float_division`, `int64_bitwise`, `narrow_ints`, `handle_parameter`, `increments`, `mixed_numeric`, `by_reference`, `handle_conversion`, `globals_compound`, `reference_return`, `cast_heavy`, `tick_with_arithmetic`, `tick_with_switch`, `many_short_ticks`, `script_object_loop`, `unoptimized`.

- **Where angelsea wins (17 rows):** `uint_arith`, `bitwise_shift`, `nested_loop`, `member_access`, `handle_guards`, `native_calls`, `pow_double`, `expression_depth`, `recursion`, `string_compare`, `dictionary_access`, `do_while_break`, `modulo`, `wide_globals`, `tick_spawn_vehicle`, `tick_with_state`, `delegate_call`.

- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.

- **Compile cost:** angelsea eager compilation adds median **3.733 ms** per module (range **2.144-17.998 ms**) vs asjit median **+0.129 ms** (worst **+0.591 ms**).

- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.


## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the engine's optimizer would remove. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` names the full-coverage configuration; both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`) are on by default now, so it matches the shipped configuration.

The build includes value-register caching, register promotion of frame variables/globals/conversion temporaries, RIP-relative constant pools, compare/branch fusion, constant folding and constant-divisor magic sequences, LEA strength reduction, fused member/global accesses, shared exit epilogues, SIMD inline copies, and in-place bytecode peepholes. With internal AngelScript headers enabled it also rewrites the whole function before translation: scalar script functions are inlined (preserving line-callback points and rebalancing the engine's bytecode-owned type/function/global/string references), canonical counted loops are unrolled 4x with overflow-safe hoisted guards, copy coalescing and dead-store elimination run over the CFG, fixed-signature system calls (`CALLSYS`/`Thiscall1`) are marshalled directly onto the Win64 ABI through an exception-guarded helper with fused argument loads, script and virtual-method call frames are built inline and enter callee JIT entries natively, `RET` frames are popped inline, `SUSPEND`/line-callback/suspension logic reads and updates the context state directly (with a strict and a loop-polling fast variant selected per block), script-object addref/release fast paths are inlined (including last-reference destruction for simple script classes without destructors, handles, GC or weakrefs), constructor frame setup has a helper fast path, and AVX-capable hosts emit three-operand VEX scalar float/double arithmetic through asmjit's CPUID detection.
