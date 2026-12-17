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
| arith_int | plain | 343.326 | 8.216 | 41.79x | 99.4% | +0.224 | 106 | 21037 |
| arith_int | linecb | 532.055 | 354.171 | 1.50x | 99.4% | +0.287 | 106 | 21037 |
| arith_float | plain | 271.127 | 11.190 | 24.23x | 99.5% | +0.271 | 123 | 31138 |
| arith_double | plain | 224.115 | 7.838 | 28.59x | 99.6% | +0.293 | 123 | 30675 |
| int64_arith | plain | 150.174 | 5.998 | 25.04x | 99.6% | +0.431 | 140 | 28477 |
| uint_arith | plain | 144.732 | 24.165 | 5.99x | 96.4% | +0.075 | 23 | 5090 |
| compare_branch | plain | 327.981 | 14.863 | 22.07x | 96.6% | +0.075 | 25 | 6040 |
| float_compare | plain | 226.805 | 7.995 | 28.37x | 97.3% | +0.082 | 32 | 7360 |
| bitwise_shift | plain | 441.988 | 18.491 | 23.90x | 99.7% | +0.358 | 157 | 32698 |
| convert | plain | 323.510 | 17.006 | 19.02x | 99.8% | +0.525 | 225 | 48506 |
| nested_loop | plain | 292.533 | 5.048 | 57.95x | 99.3% | +0.187 | 115 | 21823 |
| globals | plain | 257.419 | 5.586 | 46.09x | 99.5% | +0.237 | 125 | 21595 |
| many_locals | plain | 145.596 | 2.910 | 50.04x | 99.7% | +0.461 | 250 | 49621 |
| member_access | plain | 273.424 | 71.029 | 3.85x | 93.9% | +0.186 | 39 | 13009 |
| member_access | linecb | 351.109 | 195.579 | 1.80x | 93.9% | +0.198 | 39 | 13009 |
| handle_guards | plain | 119.581 | 29.285 | 4.08x | 93.3% | +0.156 | 34 | 11847 |
| native_calls | plain | 39.999 | 3.158 | 12.67x | 99.3% | +0.211 | 121 | 18667 |
| native_calls | linecb | 50.413 | 26.405 | 1.91x | 99.3% | +0.198 | 121 | 18667 |
| native_calls | fullcov | 40.384 | 3.169 | 12.74x | 99.3% | +0.192 | 121 | 18667 |
| generic_calls | plain | 89.502 | 56.624 | 1.58x | 97.0% | +0.081 | 24 | 4856 |
| generic_calls | linecb | 104.960 | 85.495 | 1.23x | 97.0% | +0.099 | 24 | 4856 |
| script_calls | plain | 51.294 | 2.217 | 23.14x | 96.2% | +0.067 | 34 | 7144 |
| script_calls | linecb | 71.625 | 39.318 | 1.82x | 96.2% | +0.136 | 34 | 7144 |
| script_calls | fullcov | 51.671 | 2.214 | 23.34x | 96.2% | +0.080 | 34 | 7144 |
| array_methods | plain | 12.346 | 3.174 | 3.89x | 92.0% | +0.099 | 29 | 9343 |
| array_index | plain | 51.572 | 11.947 | 4.32x | 94.5% | +0.124 | 40 | 11083 |
| array_index | fullcov | 51.742 | 11.914 | 4.34x | 94.5% | +0.124 | 40 | 11083 |
| string_build | plain | 2.719 | 0.466 | 5.83x | 97.4% | +0.059 | 30 | 6527 |
| handles | plain | 174.509 | 81.403 | 2.14x | 94.0% | +0.260 | 48 | 21219 |
| handles_nocount | plain | 91.315 | 3.688 | 24.76x | 97.8% | +0.065 | 25 | 6720 |
| value_objects | plain | 149.269 | 18.857 | 7.92x | 98.2% | +0.092 | 29 | 6749 |
| division | plain | 59.776 | 3.692 | 16.19x | 99.5% | +0.215 | 123 | 31515 |
| pow_double | plain | 40.738 | 20.181 | 2.02x | 99.7% | +0.355 | 161 | 29062 |
| pow_int | plain | 54.207 | 14.376 | 3.77x | 99.7% | +0.443 | 204 | 37133 |
| switch_heavy | plain | 67.648 | 4.723 | 14.32x | 97.5% | +0.116 | 46 | 7800 |
| bool_values | plain | 247.032 | 10.484 | 23.56x | 96.8% | +0.143 | 66 | 13168 |
| short_circuit | plain | 232.302 | 10.056 | 23.10x | 98.6% | +0.100 | 64 | 7581 |
| expression_depth | plain | 158.860 | 8.577 | 18.52x | 97.1% | +0.050 | 22 | 4879 |
| recursion | plain | 50.551 | 13.999 | 3.61x | 99.2% | +0.337 | 132 | 37189 |
| recursion | fullcov | 50.429 | 14.048 | 3.59x | 99.2% | +0.305 | 132 | 37189 |
| funcdef_callback | plain | 43.068 | 14.326 | 3.01x | 95.9% | +0.111 | 32 | 8928 |
| array_literal | plain | 15.393 | 11.238 | 1.37x | 94.3% | +0.131 | 25 | 9740 |
| dictionary_literal | plain | 70.838 | 61.200 | 1.16x | 98.3% | +0.118 | 32 | 10448 |
| try_catch | plain | 6.381 | 0.114 | 56.12x | 92.6% | +0.046 | 23 | 4994 |
| try_catch_throwing | plain | 70.232 | 44.217 | 1.59x | 91.7% | +0.135 | 30 | 9767 |
| string_compare | plain | 20.299 | 3.383 | 6.00x | 98.0% | +0.095 | 41 | 7697 |
| dictionary_access | plain | 110.752 | 83.242 | 1.33x | 98.7% | +0.160 | 53 | 12088 |
| do_while_break | plain | 76.362 | 1.579 | 48.36x | 99.2% | +0.117 | 101 | 16301 |
| modulo | plain | 49.080 | 9.678 | 5.07x | 99.7% | +0.389 | 178 | 43381 |
| negation | plain | 70.640 | 6.652 | 10.62x | 99.7% | +0.406 | 178 | 44553 |
| float_division | plain | 85.867 | 4.334 | 19.81x | 97.4% | +0.055 | 30 | 6736 |
| int64_bitwise | plain | 124.802 | 4.438 | 28.12x | 98.0% | +0.055 | 34 | 6953 |
| convert_64 | plain | 170.988 | 24.553 | 6.96x | 99.9% | +0.785 | 312 | 74711 |
| narrow_ints | plain | 142.115 | 15.839 | 8.97x | 99.9% | +0.747 | 331 | 68144 |
| handle_parameter | plain | 67.880 | 22.518 | 3.01x | 93.9% | +0.169 | 36 | 13198 |
| handle_parameter | linecb | 84.674 | 39.812 | 2.13x | 93.9% | +0.146 | 36 | 13198 |
| increments | plain | 116.946 | 3.919 | 29.84x | 99.8% | +0.501 | 256 | 60641 |
| mixed_numeric | plain | 125.996 | 18.504 | 6.81x | 98.1% | +0.081 | 35 | 6393 |
| wide_globals | plain | 53.596 | 1.501 | 35.72x | 99.8% | +0.460 | 225 | 43882 |
| by_reference | plain | 40.770 | 0.752 | 54.20x | 99.6% | +0.344 | 209 | 40732 |
| by_reference | linecb | 62.763 | 44.719 | 1.40x | 99.6% | +0.434 | 209 | 40732 |
| handle_conversion | plain | 37.674 | 22.633 | 1.66x | 95.3% | +0.271 | 63 | 25558 |
| handle_conversion | linecb | 44.540 | 33.782 | 1.32x | 95.3% | +0.291 | 63 | 25558 |
| globals_compound | plain | 45.817 | 6.643 | 6.90x | 97.4% | +0.074 | 27 | 5576 |
| reference_return | plain | 58.976 | 6.489 | 9.09x | 99.4% | +0.225 | 140 | 26511 |
| cast_heavy | plain | 1420.730 | 25.186 | 56.41x | 91.4% | +0.263 | 63 | 25537 |
| tick_spawn_vehicle | plain | 75.582 | 7.605 | 9.94x | 99.5% | +0.314 | 176 | 42398 |
| tick_spawn_vehicle | linecb | 86.562 | 24.480 | 3.54x | 99.5% | +0.325 | 176 | 42398 |
| tick_with_arithmetic | plain | 513.843 | 27.799 | 18.48x | 99.2% | +0.446 | 139 | 27403 |
| tick_with_switch | plain | 27.770 | 1.609 | 17.25x | 98.5% | +0.189 | 74 | 9989 |
| tick_with_state | plain | 29.306 | 4.422 | 6.63x | 96.0% | +0.152 | 39 | 11356 |
| many_short_ticks | plain | 24.740 | 1.630 | 15.18x | 97.4% | +0.119 | 47 | 7522 |
| many_short_ticks | fullcov | 26.257 | 1.946 | 13.49x | 97.4% | +0.212 | 47 | 7522 |
| script_object_loop | plain | 59.193 | 35.158 | 1.68x | 94.7% | +0.134 | 30 | 9796 |
| script_object_loop | linecb | 90.237 | 54.889 | 1.64x | 94.7% | +0.135 | 30 | 9796 |
| delegate_call | plain | 9.400 | 2.461 | 3.82x | 94.2% | +0.096 | 30 | 10448 |
| delegate_call | linecb | 13.123 | 8.347 | 1.57x | 94.2% | +0.144 | 30 | 10448 |
| delegate_call | fullcov | 9.066 | 2.641 | 3.43x | 94.2% | +0.132 | 30 | 10448 |
| int_divide | plain | 259.223 | 38.691 | 6.70x | 99.9% | +1.010 | 296 | 90408 |
| int_divide | intdiv | 167.265 | 25.169 | 6.65x | 99.9% | +0.736 | 296 | 76908 |
| unoptimized | plain | 16.274 | 0.888 | 18.32x | 97.4% | +0.144 | 73 | 16367 |
| unoptimized | noopt | 26.824 | 1.731 | 15.49x | 98.2% | +0.234 | 77 | 19350 |

## Progress from the optimizer passes

The earlier revision of this file measured the same rows before the full optimizer work (dual strict/fast SUSPEND variants, CFG copy coalescing, loop unrolling for both canonical and branch-carrying loops, reference-parameter inlining, direct call-argument fusion for up to five typed arguments, refcount/temporary fusions, native-call fast helpers, per-function heap-variable metadata, simple last-reference destruction, and CPU-feature-gated VEX arithmetic). The direction on the rows those passes target is the progress record:

| Workload | Before | Now | What changed |
| --- | ---: | ---: | --- |
| script_calls | 1.70x | 23.14x | Inlining of compiled script functions, counted-loop unrolling and inlined call frames |
| delegate_call | 1.40x | 3.82x | Inline bound-delegate CallPtr resolution and frame setup |
| native_calls | 1.87x | 12.67x | Direct Win64 host-call marshalling with fused argument loads and exception conversion |
| tick_spawn_vehicle | 1.31x | 9.94x | Direct host calls including typed floating-point arguments |
| string_build | 1.52x | 5.83x | Direct host calls on string operations |
| string_compare | 1.87x | 6.00x | Direct host calls on string comparisons |
| array_methods | 1.39x | 3.89x | Direct host calls on array methods and three-argument fusion |
| array_index | 1.78x | 4.32x | Direct `Thiscall1` host calls and fused object/reference arguments |
| value_objects | 5.15x | 7.92x | Direct host calls and inline frame paths |
| tick_with_state | 2.13x | 6.63x | Native script calls, virtual-method calls and heap-variable metadata |
| member_access | 2.30x | 3.85x | Inline virtual-method (`CALLINTF`) frame path and trimmed dispatch checks |
| handles | 2.01x | 2.14x | Inline script-object addref/release fast paths and fused handle assignment |
| do_while_break | 1.0x | 48.36x | Loop unrolling for branch-carrying and unconditional-back-edge loops |
| try_catch_throwing | 0.81x | 1.59x | Direct host calls and precise post-call state checks |
| line-callback median (11 rows) | 0.84x | 1.64x | Inline line-callback/suspend handling and native script calls |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **10.62x**, range **1.16x to 57.95x**. Instruction coverage median **98.1%** (91.4% to 99.9%). Build cost median **+0.160 ms**, range **+0.046 ms to +1.010 ms**. Every plain row is above interpreter parity.

- **Lowest plain rows:** `dictionary_literal` 1.16x, `dictionary_access` 1.33x, `array_literal` 1.37x, `generic_calls` 1.58x, `try_catch_throwing` 1.59x, `handle_conversion` 1.66x, `script_object_loop` 1.68x, `pow_double` 2.02x. These are dominated by engine-side allocation, hashing, delegate/interface dispatch and call setup that still go through the engine.

- **Line-callback (`linecb`) rows: 11.** Median **1.64x**, range **1.23x to 3.54x**; every line-callback row is above parity. `SUSPEND` and script calls preserve the exact callback points while keeping compiled frames.

- **Compute-heavy loops remain the fast end:** `nested_loop` 57.95x, `cast_heavy` 56.41x, `try_catch` 56.12x, `by_reference` 54.20x, `many_locals` 50.04x, `do_while_break` 48.36x, `globals` 46.09x, `arith_int` 41.79x, `wide_globals` 35.72x, `increments` 29.84x, `arith_double` 28.59x, `float_compare` 28.37x, `int64_bitwise` 28.12x.

- **Call-heavy rows:** `member_access` 3.85x, `handle_guards` 4.08x, `native_calls` 12.67x, `script_calls` 23.14x, `array_methods` 3.89x, `array_index` 4.32x, `handles` 2.14x, `value_objects` 7.92x, `try_catch_throwing` 1.59x, `tick_spawn_vehicle` 9.94x, `tick_with_switch` 17.25x, `tick_with_state` 6.63x, `script_object_loop` 1.68x, `delegate_call` 3.82x.

- **Coverage:** the shipped configuration translates `RET` and `Thiscall1` by default, inlines scalar script functions, unrolls both canonical counted loops and branch-carrying/while(true) loops, and balances the engine's bytecode-owned references when rewriting; `STR` and `CALLBND` remain unimplemented but are not produced by scripts.

- **Reading a row:** ratios move with interpreter code layout and machine state across rebuilds; compare rows within this run, not against a different build's absolute milliseconds.


## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the shipped (`plain`) configuration. Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups. Both suites ran back-to-back on the current build. `Faster` is the higher speedup ratio in this run.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 41.79x | 36.25x | asjit |
| arith_float | 24.23x | 11.59x | asjit |
| arith_double | 28.59x | 12.56x | asjit |
| int64_arith | 25.04x | 18.74x | asjit |
| uint_arith | 5.99x | 5.83x | asjit |
| compare_branch | 22.07x | 5.43x | asjit |
| float_compare | 28.37x | 29.33x | angelsea |
| bitwise_shift | 23.90x | 19.98x | asjit |
| convert | 19.02x | 3.48x | asjit |
| nested_loop | 57.95x | 41.51x | asjit |
| globals | 46.09x | 41.98x | asjit |
| many_locals | 50.04x | 49.10x | asjit |
| member_access | 3.85x | 2.93x | asjit |
| handle_guards | 4.08x | 3.82x | asjit |
| native_calls | 12.67x | 10.45x | asjit |
| generic_calls | 1.58x | 1.58x | angelsea |
| script_calls | 23.14x | 2.78x | asjit |
| array_methods | 3.89x | 4.33x | angelsea |
| array_index | 4.32x | 3.37x | asjit |
| string_build | 5.83x | 6.42x | angelsea |
| handles | 2.14x | 1.83x | asjit |
| handles_nocount | 24.76x | 20.59x | asjit |
| value_objects | 7.92x | 5.33x | asjit |
| division | 16.19x | 21.07x | angelsea |
| pow_double | 2.02x | 1.88x | asjit |
| pow_int | 3.77x | 1.74x | asjit |
| switch_heavy | 14.32x | 5.75x | asjit |
| bool_values | 23.56x | 20.83x | asjit |
| short_circuit | 23.10x | 5.62x | asjit |
| expression_depth | 18.52x | 22.57x | angelsea |
| recursion | 3.61x | 4.00x | angelsea |
| funcdef_callback | 3.01x | 1.98x | asjit |
| array_literal | 1.37x | 0.72x | asjit |
| dictionary_literal | 1.16x | 0.96x | asjit |
| try_catch | 56.12x | 43.91x | asjit |
| try_catch_throwing | 1.59x | 0.96x | mismatch |
| string_compare | 6.00x | 7.40x | angelsea |
| dictionary_access | 1.33x | 1.73x | angelsea |
| do_while_break | 48.36x | 41.43x | asjit |
| modulo | 5.07x | 5.93x | angelsea |
| negation | 10.62x | 9.81x | asjit |
| float_division | 19.81x | 18.62x | asjit |
| int64_bitwise | 28.12x | 30.68x | angelsea |
| convert_64 | 6.96x | 0.97x | mismatch |
| narrow_ints | 8.97x | 8.53x | asjit |
| handle_parameter | 3.01x | 2.83x | asjit |
| increments | 29.84x | 10.39x | asjit |
| mixed_numeric | 6.81x | 4.18x | asjit |
| wide_globals | 35.72x | 36.24x | angelsea |
| by_reference | 54.20x | 61.77x | angelsea |
| handle_conversion | 1.66x | 1.55x | asjit |
| globals_compound | 6.90x | 0.49x | asjit |
| reference_return | 9.09x | 4.20x | asjit |
| cast_heavy | 56.41x | 1.03x | asjit |
| tick_spawn_vehicle | 9.94x | 8.33x | asjit |
| tick_with_arithmetic | 18.48x | 11.58x | asjit |
| tick_with_switch | 17.25x | 5.41x | asjit |
| tick_with_state | 6.63x | 6.14x | asjit |
| many_short_ticks | 15.18x | 3.46x | asjit |
| script_object_loop | 1.68x | 1.61x | asjit |
| delegate_call | 3.82x | 1.26x | asjit |
| int_divide | 6.70x | 4.68x | mismatch |
| unoptimized | 18.32x | 13.97x | asjit |

### What the comparison shows

- **asjit is faster on 47 of 60 comparable rows**, angelsea on 13. Median speedup is **13.49x** for asjit and **5.88x** for angelsea over their own interpreters.

- **Where asjit wins (47 rows):** `arith_int`, `arith_float`, `arith_double`, `int64_arith`, `uint_arith`, `compare_branch`, `bitwise_shift`, `convert`, `nested_loop`, `globals`, `many_locals`, `member_access`, `handle_guards`, `native_calls`, `script_calls`, `array_index`, `handles`, `handles_nocount`, `value_objects`, `pow_double`, `pow_int`, `switch_heavy`, `bool_values`, `short_circuit`, `funcdef_callback`, `array_literal`, `dictionary_literal`, `try_catch`, `do_while_break`, `negation`, `float_division`, `narrow_ints`, `handle_parameter`, `increments`, `mixed_numeric`, `handle_conversion`, `globals_compound`, `reference_return`, `cast_heavy`, `tick_spawn_vehicle`, `tick_with_arithmetic`, `tick_with_switch`, `tick_with_state`, `many_short_ticks`, `script_object_loop`, `delegate_call`, `unoptimized`.

- **Where angelsea wins (13 rows):** `float_compare`, `generic_calls`, `array_methods`, `string_build`, `division`, `expression_depth`, `recursion`, `string_compare`, `dictionary_access`, `modulo`, `int64_bitwise`, `wide_globals`, `by_reference`.

- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.

- **Compile cost:** angelsea eager compilation adds median **3.771 ms** per module (range **2.287-15.445 ms**) vs asjit median **+0.160 ms** (worst **+1.010 ms**).

- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.


## Native C++ comparison

`asjit_native_bench` measures hand-written C++ translations of a representative subset of the workloads, compiled Release /O2 with the same MSVC toolchain. Native timings are the cost of a direct compiled C++ loop/object without AngelScript's runtime boundary; they omit script handle/GC/exception semantics and some rows are further optimized by MSVC (for example `narrow_ints`, `wide_globals` and `by_reference` fold to a closed form and round to zero, and `script_object_loop`/`delegate_call` are inlined). The table pairs native time with the asjit and angelsea JIT times from the run above:

| Workload | Native C++ ms | asjit JIT ms | angelsea JIT ms | asjit / native |
| --- | ---: | ---: | ---: | ---: |
| arith_int | 13.968 | 8.216 | 10.501 | 0.59x |
| arith_float | 9.579 | 11.190 | 24.395 | 1.17x |
| arith_double | 7.137 | 7.838 | 20.385 | 1.10x |
| int64_arith | 6.022 | 5.998 | 8.883 | 1.00x |
| uint_arith | 27.305 | 24.165 | 24.548 | 0.89x |
| compare_branch | 7.662 | 14.863 | 59.995 | 1.94x |
| float_compare | 6.890 | 7.995 | 7.454 | 1.16x |
| bitwise_shift | 22.288 | 18.491 | 22.472 | 0.83x |
| convert | 8.252 | 17.006 | 97.731 | 2.06x |
| nested_loop | 1.610 | 5.048 | 6.932 | 3.14x |
| globals | 3.776 | 5.586 | 6.370 | 1.48x |
| many_locals | 2.724 | 2.910 | 3.343 | 1.07x |
| native_calls | 1.476 | 3.158 | 3.952 | 2.14x |
| script_calls | 0.736 | 2.217 | 20.546 | 3.01x |
| array_methods | 0.712 | 3.174 | 2.967 | 4.46x |
| array_index | 0.403 | 11.947 | 17.112 | 29.65x |
| string_compare | 1.017 | 3.383 | 2.847 | 3.33x |
| switch_heavy | 1.246 | 4.723 | 15.274 | 3.79x |
| short_circuit | 3.213 | 10.056 | 48.217 | 3.13x |
| expression_depth | 9.968 | 8.577 | 8.896 | 0.86x |
| recursion | 1.942 | 13.999 | 15.707 | 7.21x |
| do_while_break | 1.046 | 1.579 | 1.850 | 1.51x |
| modulo | 9.683 | 9.678 | 9.694 | 1.00x |
| negation | 1.807 | 6.652 | 10.774 | 3.68x |
| float_division | 2.135 | 4.334 | 4.957 | 2.03x |
| int64_bitwise | 8.136 | 4.438 | 4.634 | 0.55x |
| narrow_ints | <0.001 | 15.839 | 20.710 | — |
| increments | 3.384 | 3.919 | 14.026 | 1.16x |
| wide_globals | <0.001 | 1.501 | 1.855 | — |
| by_reference | <0.001 | 0.752 | 0.947 | — |
| globals_compound | 0.517 | 6.643 | 106.069 | 12.85x |
| bool_values | 3.630 | 10.484 | 15.057 | 2.89x |
| handle_guards | 0.933 | 29.285 | 36.135 | 31.39x |
| member_access | 2.263 | 71.029 | 102.534 | 31.39x |
| script_object_loop | 0.344 | 35.158 | 32.643 | 102.20x |
| delegate_call | 0.074 | 2.461 | 6.455 | 33.26x |

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the engine's optimizer would remove. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` names the full-coverage configuration; both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`) are on by default now, so it matches the shipped configuration.

The build includes value-register caching, register promotion of frame variables/globals/conversion temporaries, RIP-relative constant pools, compare/branch fusion, constant folding and constant-divisor magic sequences, integer identity folding, LEA strength reduction, fused member/global accesses, shared exit epilogues, SIMD inline copies, and in-place bytecode peepholes. With internal AngelScript headers enabled it also rewrites the whole function before translation: scalar script functions are inlined (preserving line-callback points and rebalancing the engine's bytecode-owned type/function/global/string references), canonical counted loops are unrolled 4x and branch-carrying/unconditional-back-edge loops are unrolled 4x with condition-preserving fallthrough, copy coalescing and dead-store elimination run over the CFG, fixed-signature system calls (`CALLSYS`/`Thiscall1`) are marshalled directly onto the Win64 ABI through an exception-guarded helper with fused argument loads for up to five integer and floating-point arguments, script and virtual-method call frames are built inline and enter callee JIT entries natively, `CallPtr` has inline fast paths for script function pointers and bound delegates, heap-variable clearing is gated by a per-function metadata byte in the code header, `RET` frames are popped inline, `SUSPEND`/line-callback/suspension logic reads and updates the context state directly with strict and fast block variants, script-object addref/release fast paths are inlined including last-reference destruction for simple script classes, constructor frame setup has a helper fast path, and AVX-capable hosts emit three-operand VEX scalar float/double arithmetic through asmjit's CPUID detection.
