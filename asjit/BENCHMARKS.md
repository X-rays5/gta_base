# asjit benchmarks

Results from `asjit_bench` on the current build. The benchmark compares the same script on two engines that differ only in whether `asjit::Attach` was called; the interpreter is the same in both arms, so the ratio is the JIT's effect.

## Environment

- Release build, MSVC 19.51 (1951)
- AMD Ryzen 7 9800X3D, Windows 11
- `asjit_bench --reps 5 --csv`: one clean run, per row fastest of 5 timed runs per arm, two untimed warm-ups per arm
- Build ±ms is `build_jit_ms - build_interp_ms` from that row; exit status 0, every row passed both-arm agreement and compiled-entry checks
- Ratios are measured within the same process and build; absolute timings and ratios shift across rebuilds because linking moves the interpreter's code

## Results

| Workload | Cfg | Interp ms | JIT ms | Speedup | Instr cov | Build ±ms | Blocks | Code B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| arith_int | plain | 326.885 | 20.390 | 16.03x | 98.4% | +0.151 | 40 | 6881 |
| arith_int | linecb | 461.456 | 355.625 | 1.30x | 98.4% | +0.133 | 40 | 6881 |
| arith_float | plain | 236.209 | 14.836 | 15.92x | 98.5% | +0.086 | 45 | 9861 |
| arith_double | plain | 191.134 | 11.136 | 17.16x | 98.7% | +0.105 | 45 | 9855 |
| int64_arith | plain | 129.177 | 7.177 | 18.00x | 98.9% | +0.095 | 50 | 8957 |
| uint_arith | plain | 131.115 | 26.930 | 4.87x | 96.4% | +0.062 | 23 | 3708 |
| compare_branch | plain | 281.288 | 24.156 | 11.64x | 96.6% | +0.055 | 25 | 4642 |
| float_compare | plain | 197.520 | 13.469 | 14.66x | 97.3% | +0.047 | 32 | 5505 |
| bitwise_shift | plain | 371.742 | 22.235 | 16.72x | 99.0% | +0.107 | 55 | 9861 |
| convert | plain | 301.404 | 20.501 | 14.70x | 99.3% | +0.151 | 75 | 13854 |
| nested_loop | plain | 249.598 | 13.974 | 17.86x | 98.3% | +0.083 | 49 | 7868 |
| globals | plain | 227.994 | 11.779 | 19.36x | 98.5% | +0.076 | 47 | 7084 |
| many_locals | plain | 132.029 | 8.103 | 16.29x | 99.2% | +0.114 | 88 | 15638 |
| member_access | plain | 243.770 | 94.985 | 2.57x | 93.9% | +0.130 | 39 | 7739 |
| member_access | linecb | 322.193 | 204.484 | 1.58x | 93.9% | +0.141 | 39 | 7739 |
| handle_guards | plain | 116.575 | 38.652 | 3.02x | 93.3% | +0.089 | 34 | 6712 |
| native_calls | plain | 37.900 | 5.876 | 6.45x | 98.0% | +0.094 | 43 | 5477 |
| native_calls | linecb | 50.883 | 27.683 | 1.84x | 98.0% | +0.082 | 43 | 5477 |
| native_calls | fullcov | 39.043 | 5.832 | 6.69x | 98.0% | +0.060 | 43 | 5477 |
| generic_calls | plain | 86.007 | 56.923 | 1.51x | 97.0% | +0.066 | 24 | 3135 |
| generic_calls | linecb | 104.061 | 87.871 | 1.18x | 97.0% | +0.074 | 24 | 3135 |
| script_calls | plain | 49.705 | 2.594 | 19.16x | 96.2% | +0.071 | 34 | 5101 |
| script_calls | linecb | 69.272 | 42.142 | 1.64x | 96.2% | +0.108 | 34 | 5101 |
| script_calls | fullcov | 49.226 | 2.595 | 18.97x | 96.2% | +0.059 | 34 | 5101 |
| array_methods | plain | 12.380 | 3.816 | 3.24x | 92.0% | +0.080 | 29 | 5849 |
| array_index | plain | 48.978 | 18.560 | 2.64x | 94.5% | +0.091 | 40 | 7229 |
| array_index | fullcov | 49.250 | 18.741 | 2.63x | 94.5% | +0.094 | 40 | 7229 |
| string_build | plain | 2.771 | 0.554 | 5.00x | 97.4% | +0.034 | 30 | 4821 |
| handles | plain | 176.710 | 84.091 | 2.10x | 94.0% | +0.153 | 48 | 11627 |
| handles_nocount | plain | 82.097 | 8.400 | 9.77x | 97.8% | +0.029 | 25 | 4421 |
| value_objects | plain | 148.705 | 19.470 | 7.64x | 98.2% | +0.052 | 29 | 4792 |
| division | plain | 55.888 | 15.703 | 3.56x | 98.6% | +0.086 | 45 | 9963 |
| pow_double | plain | 40.261 | 22.983 | 1.75x | 99.0% | +0.122 | 59 | 8422 |
| pow_int | plain | 50.264 | 12.156 | 4.13x | 99.3% | +0.101 | 78 | 10991 |
| switch_heavy | plain | 63.301 | 25.444 | 2.49x | 98.0% | +0.125 | 58 | 8736 |
| bool_values | plain | 237.503 | 35.596 | 6.67x | 96.8% | +0.119 | 66 | 7792 |
| short_circuit | plain | 225.003 | 16.200 | 13.89x | 98.6% | +0.068 | 64 | 5819 |
| expression_depth | plain | 151.705 | 8.598 | 17.64x | 97.1% | +0.043 | 22 | 3436 |
| recursion | plain | 48.948 | 23.422 | 2.09x | 98.1% | +0.142 | 54 | 9082 |
| recursion | fullcov | 49.172 | 23.373 | 2.10x | 98.1% | +0.110 | 54 | 9082 |
| funcdef_callback | plain | 42.528 | 32.188 | 1.32x | 95.9% | +0.092 | 32 | 5536 |
| array_literal | plain | 16.229 | 11.768 | 1.38x | 94.3% | +0.087 | 25 | 5848 |
| dictionary_literal | plain | 71.010 | 63.069 | 1.13x | 98.3% | +0.095 | 32 | 6679 |
| try_catch | plain | 6.139 | 0.369 | 16.63x | 92.6% | +0.004 | 23 | 3457 |
| try_catch_throwing | plain | 68.942 | 45.687 | 1.51x | 91.7% | +0.096 | 30 | 5983 |
| string_compare | plain | 19.611 | 4.097 | 4.79x | 98.0% | +0.029 | 41 | 5862 |
| dictionary_access | plain | 115.785 | 89.193 | 1.30x | 98.7% | +0.105 | 53 | 8105 |
| do_while_break | plain | 72.177 | 5.035 | 14.33x | 97.6% | +0.029 | 35 | 5365 |
| modulo | plain | 46.133 | 9.781 | 4.72x | 99.2% | +0.130 | 64 | 12539 |
| negation | plain | 65.466 | 6.715 | 9.75x | 99.2% | +0.123 | 64 | 13790 |
| float_division | plain | 85.198 | 6.681 | 12.75x | 97.4% | +0.022 | 30 | 4858 |
| int64_bitwise | plain | 117.147 | 12.643 | 9.27x | 98.0% | +0.043 | 34 | 4002 |
| convert_64 | plain | 159.539 | 24.864 | 6.42x | 99.6% | +0.210 | 102 | 20316 |
| narrow_ints | plain | 139.223 | 16.985 | 8.20x | 99.6% | +0.207 | 109 | 17850 |
| handle_parameter | plain | 66.609 | 23.805 | 2.80x | 93.9% | +0.092 | 36 | 7226 |
| handle_parameter | linecb | 83.181 | 43.859 | 1.90x | 93.9% | +0.106 | 36 | 7226 |
| increments | plain | 112.781 | 15.920 | 7.08x | 99.4% | +0.170 | 94 | 11656 |
| mixed_numeric | plain | 118.375 | 22.064 | 5.37x | 98.1% | +0.062 | 35 | 4598 |
| wide_globals | plain | 51.575 | 2.908 | 17.73x | 99.3% | +0.090 | 75 | 12670 |
| by_reference | plain | 37.769 | 3.011 | 12.54x | 96.8% | +0.024 | 33 | 5750 |
| by_reference | linecb | 61.026 | 47.381 | 1.29x | 96.8% | +0.092 | 33 | 5750 |
| handle_conversion | plain | 38.059 | 27.740 | 1.37x | 94.7% | +0.142 | 57 | 14303 |
| handle_conversion | linecb | 45.681 | 38.059 | 1.20x | 94.7% | +0.152 | 57 | 14303 |
| globals_compound | plain | 43.973 | 6.060 | 7.26x | 97.4% | +0.058 | 27 | 3796 |
| reference_return | plain | 57.235 | 8.979 | 6.37x | 98.5% | +0.089 | 50 | 7182 |
| cast_heavy | plain | 1439.928 | 26.793 | 53.74x | 91.4% | +0.172 | 63 | 13258 |
| tick_spawn_vehicle | plain | 79.242 | 15.373 | 5.15x | 99.0% | +0.134 | 80 | 12413 |
| tick_spawn_vehicle | linecb | 92.613 | 31.446 | 2.95x | 99.0% | +0.136 | 80 | 12413 |
| tick_with_arithmetic | plain | 427.742 | 26.817 | 15.95x | 98.5% | +0.158 | 73 | 11470 |
| tick_with_switch | plain | 19.811 | 3.595 | 5.51x | 97.1% | +0.088 | 40 | 5299 |
| tick_with_state | plain | 20.867 | 4.553 | 4.58x | 96.0% | +0.100 | 39 | 7104 |
| many_short_ticks | plain | 22.967 | 2.505 | 9.17x | 97.4% | +0.105 | 47 | 5276 |
| many_short_ticks | fullcov | 24.876 | 3.565 | 6.98x | 97.4% | +0.119 | 47 | 5276 |
| script_object_loop | plain | 77.678 | 38.944 | 1.99x | 94.7% | +0.047 | 30 | 5777 |
| script_object_loop | linecb | 65.084 | 58.618 | 1.11x | 94.7% | +0.114 | 30 | 5777 |
| delegate_call | plain | 7.928 | 5.646 | 1.40x | 94.2% | +0.083 | 30 | 5352 |
| delegate_call | linecb | 11.947 | 11.630 | 1.03x | 94.2% | +0.083 | 30 | 5352 |
| delegate_call | fullcov | 7.839 | 5.661 | 1.38x | 94.2% | +0.076 | 30 | 5352 |
| int_divide | plain | 245.775 | 38.495 | 6.38x | 99.7% | +0.255 | 98 | 22551 |
| int_divide | intdiv | 156.412 | 25.671 | 6.09x | 99.6% | +0.226 | 98 | 20286 |
| unoptimized | plain | 22.941 | 1.273 | 18.03x | 97.4% | +0.083 | 73 | 10425 |
| unoptimized | noopt | 25.775 | 2.535 | 10.17x | 98.2% | +0.111 | 77 | 12169 |

## Progress from the internal-header passes

The previous revision of this file measured the same 82 rows before internal AngelScript headers were enabled. Those ratios are not directly comparable in absolute time (the interpreter column moves with code layout), but the direction on the rows the new passes target is the progress record:

| Workload | Before | Now | What changed |
| --- | ---: | ---: | --- |
| script_calls | 1.70x | 19.16x | Inlining of compiled script functions plus unrolled counted loops |
| native_calls | 1.87x | 6.45x | Direct Win64 host-call marshalling through the exception-guarded helper |
| tick_spawn_vehicle | 1.31x | 5.15x | Direct host calls for the tick's native calls |
| string_build | 1.52x | 5.00x | Direct host calls on string operations |
| string_compare | 1.87x | 4.79x | Direct host calls on string comparisons |
| array_methods | 1.39x | 3.24x | Direct host calls on array methods |
| array_index | 1.78x | 2.64x | Direct `Thiscall1` host call enabled by default |
| value_objects | 5.15x | 7.64x | Direct host calls and inline frame paths |
| tick_with_state | 2.13x | 4.58x | Native script calls and virtual-method calls |
| member_access | 2.30x | 2.57x | Inline virtual-method (`CALLINTF`) frame path |
| handles | 2.01x | 2.10x | Inline script-object addref/release fast path |
| try_catch_throwing | 0.81x | 1.51x | Direct host calls and precise post-call state checks |
| line-callback median (11 rows) | 0.84x | 1.30x | Inline line-callback/suspend handling and native script calls |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **6.45x**, range **1.13x to 53.74x**. Instruction coverage median **98.0%** (91.4% to 99.7%). Build cost median **+0.093 ms**, range **+0.004 ms to +0.255 ms**. Every plain row is above interpreter parity.
- **Lowest plain rows:** `dictionary_literal` 1.13x, `dictionary_access` 1.30x, `funcdef_callback` 1.32x, `handle_conversion` 1.37x, `array_literal` 1.38x, `delegate_call` 1.40x, `generic_calls` 1.51x, `try_catch_throwing` 1.51x. These are dominated by engine-side allocation, hashing, delegate/interface dispatch and call setup that still go through the engine.
- **Line-callback (`linecb`) rows: 11.** Median **1.30x**, range **1.03x to 2.95x**; every line-callback row is above parity. The previous build lost on every line-callback row (median 0.84x); `SUSPEND` and script calls now preserve the exact callback points while keeping compiled frames.
- **Compute-heavy loops remain the fast end:** `cast_heavy` 53.74x, `globals` 19.36x, `script_calls` 19.16x, `unoptimized` 18.03x, `int64_arith` 18.00x, `nested_loop` 17.86x, `wide_globals` 17.73x, `expression_depth` 17.64x, `arith_double` 17.16x, `bitwise_shift` 16.72x, `try_catch` 16.63x, `many_locals` 16.29x, `arith_int` 16.03x.
- **Call-heavy rows:** `script_calls` 19.16x, `many_short_ticks` 9.17x, `value_objects` 7.64x, `native_calls` 6.45x, `tick_spawn_vehicle` 5.15x, `string_build` 5.00x, `string_compare` 4.79x, `tick_with_state` 4.58x, `array_methods` 3.24x, `handle_guards` 3.02x, `array_index` 2.64x, `member_access` 2.57x, `handles` 2.10x, `recursion` 2.09x, `script_object_loop` 1.99x, `generic_calls` 1.51x, `try_catch_throwing` 1.51x.
- **Coverage:** the shipped configuration translates `RET` and `Thiscall1` as well now (both `Options` flags default on), and the whole-function bytecode pass inlines scalar script functions and unrolls counted loops; `STR` and `CALLBND` remain unimplemented but are not produced by scripts.
- **Reading a row:** ratios move with interpreter code layout and machine state across rebuilds; compare rows within this run, not against a different build's absolute milliseconds.

## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the shipped (`plain`) configuration. Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups. Both suites ran back-to-back on the current build.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 16.03x | 35.39x | angelsea |
| arith_float | 15.92x | 7.92x | asjit |
| arith_double | 17.16x | 13.35x | asjit |
| int64_arith | 18.00x | 18.10x | angelsea |
| uint_arith | 4.87x | 6.26x | angelsea |
| compare_branch | 11.64x | 5.38x | asjit |
| float_compare | 14.66x | 29.46x | angelsea |
| bitwise_shift | 16.72x | 19.86x | angelsea |
| convert | 14.70x | 3.39x | asjit |
| nested_loop | 17.86x | 57.11x | angelsea |
| globals | 19.36x | 40.53x | angelsea |
| many_locals | 16.29x | 32.64x | angelsea |
| member_access | 2.57x | 2.97x | angelsea |
| handle_guards | 3.02x | 3.84x | angelsea |
| native_calls | 6.45x | 13.07x | angelsea |
| generic_calls | 1.51x | 1.56x | angelsea |
| script_calls | 19.16x | 2.83x | asjit |
| array_methods | 3.24x | 4.47x | angelsea |
| array_index | 2.64x | 4.55x | angelsea |
| string_build | 5.00x | 5.35x | angelsea |
| handles | 2.10x | 1.82x | asjit |
| handles_nocount | 9.77x | 19.70x | angelsea |
| value_objects | 7.64x | 5.36x | asjit |
| division | 3.56x | 17.02x | angelsea |
| pow_double | 1.75x | 1.73x | asjit |
| pow_int | 4.13x | 1.92x | asjit |
| switch_heavy | 2.49x | 5.57x | angelsea |
| bool_values | 6.67x | 22.50x | angelsea |
| short_circuit | 13.89x | 5.68x | asjit |
| expression_depth | 17.64x | 20.37x | angelsea |
| recursion | 2.09x | 4.20x | angelsea |
| funcdef_callback | 1.32x | 1.96x | angelsea |
| array_literal | 1.38x | 0.70x | asjit |
| dictionary_literal | 1.13x | 1.06x | asjit |
| try_catch | 16.63x | 63.61x | angelsea |
| try_catch_throwing | 1.51x | 1.00x | mismatch |
| string_compare | 4.79x | 7.13x | angelsea |
| dictionary_access | 1.30x | 1.15x | asjit |
| do_while_break | 14.33x | 41.29x | angelsea |
| modulo | 4.72x | 5.94x | angelsea |
| negation | 9.75x | 8.40x | asjit |
| float_division | 12.75x | 18.83x | angelsea |
| int64_bitwise | 9.27x | 30.22x | angelsea |
| convert_64 | 6.42x | 0.95x | mismatch |
| narrow_ints | 8.20x | 9.28x | angelsea |
| handle_parameter | 2.80x | 3.01x | angelsea |
| increments | 7.08x | 10.03x | angelsea |
| mixed_numeric | 5.37x | 4.20x | asjit |
| wide_globals | 17.73x | 37.53x | angelsea |
| by_reference | 12.54x | 50.25x | angelsea |
| handle_conversion | 1.37x | 1.18x | asjit |
| globals_compound | 7.26x | 0.48x | asjit |
| reference_return | 6.37x | 4.33x | asjit |
| cast_heavy | 53.74x | 1.04x | asjit |
| tick_spawn_vehicle | 5.15x | 8.39x | angelsea |
| tick_with_arithmetic | 15.95x | 12.06x | asjit |
| tick_with_switch | 5.51x | 5.68x | angelsea |
| tick_with_state | 4.58x | 5.98x | angelsea |
| many_short_ticks | 9.17x | 3.50x | asjit |
| script_object_loop | 1.99x | 1.58x | asjit |
| delegate_call | 1.40x | 1.30x | asjit |
| int_divide | 6.38x | 4.91x | mismatch |
| unoptimized | 18.03x | 14.97x | asjit |

### What the comparison shows

- **asjit is faster on 24 of 60 comparable rows**, angelsea on 36. Median speedup is **6.88x** for asjit and **5.81x** for angelsea over their own interpreters.
- **Where asjit wins (24 rows):** `arith_float`, `arith_double`, `compare_branch`, `convert`, `script_calls`, `handles`, `value_objects`, `pow_double`, `pow_int`, `short_circuit`, `array_literal`, `dictionary_literal`, `dictionary_access`, `negation`, `mixed_numeric`, `handle_conversion`, `globals_compound`, `reference_return`, `cast_heavy`, `tick_with_arithmetic`, `many_short_ticks`, `script_object_loop`, `delegate_call`, `unoptimized`.
- **Where angelsea wins (36 rows):** `arith_int`, `int64_arith`, `uint_arith`, `float_compare`, `bitwise_shift`, `nested_loop`, `globals`, `many_locals`, `member_access`, `handle_guards`, `native_calls`, `generic_calls`, `array_methods`, `array_index`, `string_build`, `handles_nocount`, `division`, `switch_heavy`, `bool_values`, `expression_depth`, `recursion`, `funcdef_callback`, `try_catch`, `string_compare`, `do_while_break`, `modulo`, `float_division`, `int64_bitwise`, `narrow_ints`, `handle_parameter`, `increments`, `wide_globals`, `by_reference`, `tick_spawn_vehicle`, `tick_with_switch`, `tick_with_state`.
- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.
- **Compile cost:** angelsea eager compilation adds median **3.458 ms** per module (range **2.069-20.138 ms**) vs asjit median **+0.093 ms** (worst **+0.255 ms**).
- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the engine's optimizer would remove. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` names the full-coverage configuration; both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`) are on by default now, so it matches the shipped configuration.

The build includes value-register caching, register promotion of frame variables/globals/conversion temporaries, RIP-relative constant pools, compare/branch fusion, constant folding and constant-divisor magic sequences, LEA strength reduction, fused member/global accesses, shared exit epilogues, SIMD inline copies, and an in-place bytecode peephole pass. With internal AngelScript headers enabled it also rewrites the whole function before translation: scalar script functions are inlined (preserving line-callback points), canonical counted loops are unrolled 4x with overflow-safe guards, system calls of fixed signatures are marshalled directly onto the Win64 ABI through an exception-guarded helper (`CALLSYS`/`Thiscall1`), script and virtual-method call frames are built inline and enter callee JIT entries natively, `RET` frames are popped inline, `SUSPEND`/line-callback/suspension logic reads and updates the context state directly, and the common script-object addref/release fast path is inlined.
