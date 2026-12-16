# asjit benchmarks

Results from `asjit_bench` on the current build. The benchmark compares the same script on two engines that differ only in whether `asjit::Attach` was called; the interpreter is the same in both arms, so the ratio is the JIT's effect.

## Environment

- Release build, MSVC 19.51 (1951)
- AMD Ryzen 7 9800X3D, Windows 11
- 7 repetitions per arm, fastest reported; two untimed warm-up runs in front
- Exit status 0: every row passed both arm-agreement and compiled-entry checks

## Results

| Workload | Cfg | Interp ms | JIT ms | Speedup | Instr cov | Build ±ms | Blocks | Code B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| arith_int | plain | 475.897 | 22.647 | 21.01x | 91.3% | +0.031 | 17 | 733 |
| arith_int | linecb | 631.136 | 740.392 | 0.85x | 91.3% | +0.064 | 17 | 733 |
| arith_float | plain | 356.069 | 19.325 | 18.43x | 91.8% | +0.035 | 18 | 875 |
| arith_double | plain | 305.487 | 40.865 | 7.48x | 92.5% | +0.045 | 18 | 910 |
| int64_arith | plain | 197.933 | 9.190 | 21.54x | 93.2% | +0.010 | 19 | 876 |
| uint_arith | plain | 185.928 | 27.114 | 6.86x | 92.9% | +0.038 | 22 | 858 |
| compare_branch | plain | 426.162 | 22.682 | 18.79x | 93.2% | +0.051 | 24 | 954 |
| float_compare | plain | 314.640 | 17.643 | 17.83x | 94.6% | +0.055 | 31 | 1176 |
| bitwise_shift | plain | 561.992 | 25.921 | 21.68x | 93.4% | +0.034 | 20 | 864 |
| convert | plain | 420.384 | 104.890 | 4.01x | 94.9% | +0.073 | 24 | 1083 |
| nested_loop | plain | 378.293 | 13.375 | 28.28x | 93.2% | +0.024 | 26 | 907 |
| globals | plain | 350.702 | 18.639 | 18.82x | 92.0% | +0.021 | 19 | 920 |
| many_locals | plain | 197.307 | 7.768 | 25.40x | 95.5% | +0.040 | 33 | 1236 |
| member_access | plain | 329.666 | 154.856 | 2.13x | 87.8% | +0.115 | 38 | 2770 |
| member_access | linecb | 401.584 | 478.924 | 0.84x | 87.8% | +0.126 | 38 | 2770 |
| handle_guards | plain | 167.788 | 65.004 | 2.58x | 86.7% | +0.085 | 33 | 2434 |
| native_calls | plain | 46.724 | 24.315 | 1.92x | 88.6% | +0.034 | 15 | 670 |
| native_calls | linecb | 57.645 | 72.718 | 0.79x | 88.6% | +0.057 | 15 | 670 |
| native_calls | fullcov | 46.760 | 24.348 | 1.92x | 94.3% | +0.034 | 17 | 738 |
| generic_calls | plain | 101.509 | 56.621 | 1.79x | 94.0% | +0.046 | 23 | 1077 |
| generic_calls | linecb | 115.848 | 135.241 | 0.86x | 94.0% | +0.059 | 23 | 1077 |
| script_calls | plain | 66.549 | 41.850 | 1.59x | 87.1% | +0.045 | 23 | 1128 |
| script_calls | linecb | 83.424 | 117.941 | 0.71x | 87.1% | +0.072 | 23 | 1128 |
| script_calls | fullcov | 66.087 | 69.400 | 0.95x | 93.5% | +0.050 | 24 | 1323 |
| array_methods | plain | 13.506 | 9.153 | 1.48x | 84.0% | +0.037 | 28 | 1872 |
| array_index | plain | 65.991 | 37.470 | 1.76x | 83.5% | +0.092 | 39 | 2153 |
| array_index | fullcov | 64.776 | 76.302 | 0.85x | 94.5% | +0.101 | 40 | 2614 |
| string_build | plain | 2.932 | 1.982 | 1.48x | 94.7% | +0.047 | 29 | 1510 |
| handles | plain | 265.822 | 127.051 | 2.09x | 88.1% | +0.154 | 45 | 4784 |
| handles_nocount | plain | 142.891 | 8.732 | 16.36x | 95.5% | +0.035 | 24 | 1820 |
| value_objects | plain | 247.376 | 41.528 | 5.96x | 96.5% | +0.066 | 28 | 1894 |
| division | plain | 90.759 | 16.949 | 5.35x | 92.0% | +0.032 | 18 | 884 |
| pow_double | plain | 44.870 | 24.670 | 1.82x | 94.7% | +0.069 | 24 | 1305 |
| pow_int | plain | 79.313 | 13.023 | 6.09x | 96.3% | +0.050 | 34 | 1802 |
| switch_heavy | plain | 98.981 | 44.764 | 2.21x | 92.4% | +0.067 | 30 | 1265 |
| bool_values | plain | 374.297 | 35.915 | 10.42x | 93.6% | +0.120 | 65 | 3021 |
| short_circuit | plain | 326.668 | 18.416 | 17.74x | 97.2% | +0.074 | 63 | 1612 |
| expression_depth | plain | 225.493 | 9.144 | 24.66x | 94.1% | +0.028 | 21 | 898 |
| recursion | plain | 65.662 | 36.898 | 1.78x | 91.9% | +0.059 | 26 | 1256 |
| recursion | fullcov | 66.018 | 68.992 | 0.96x | 95.9% | +0.086 | 28 | 1414 |
| funcdef_callback | plain | 70.932 | 33.348 | 2.13x | 91.8% | +0.069 | 31 | 2388 |
| array_literal | plain | 16.362 | 13.949 | 1.17x | 86.8% | +0.058 | 24 | 2167 |
| dictionary_literal | plain | 74.809 | 71.940 | 1.04x | 96.6% | +0.088 | 31 | 2563 |
| try_catch | plain | 9.066 | 0.370 | 24.48x | 88.9% | +0.029 | 22 | 789 |
| try_catch_throwing | plain | 88.118 | 107.432 | 0.82x | 83.3% | +0.087 | 29 | 2038 |
| string_compare | plain | 22.944 | 13.773 | 1.67x | 96.0% | +0.070 | 40 | 1850 |
| dictionary_access | plain | 122.180 | 109.384 | 1.12x | 97.4% | +0.094 | 52 | 2947 |
| do_while_break | plain | 105.305 | 5.211 | 20.21x | 95.2% | +0.050 | 34 | 1145 |
| modulo | plain | 77.291 | 9.792 | 7.89x | 95.2% | +0.026 | 25 | 1326 |
| negation | plain | 110.855 | 9.618 | 11.53x | 95.3% | +0.045 | 25 | 1197 |
| float_division | plain | 127.356 | 7.083 | 17.98x | 94.7% | +0.047 | 29 | 1172 |
| int64_bitwise | plain | 182.870 | 12.885 | 14.19x | 96.0% | +0.047 | 33 | 1311 |
| convert_64 | plain | 256.730 | 41.232 | 6.23x | 97.0% | +0.077 | 31 | 1699 |
| narrow_ints | plain | 228.553 | 22.856 | 10.00x | 97.0% | +0.051 | 34 | 1654 |
| handle_parameter | plain | 102.535 | 44.358 | 2.31x | 87.7% | +0.089 | 36 | 2702 |
| handle_parameter | linecb | 122.439 | 148.475 | 0.82x | 87.7% | +0.113 | 36 | 2702 |
| increments | plain | 187.379 | 16.029 | 11.69x | 96.7% | +0.054 | 39 | 1603 |
| mixed_numeric | plain | 172.385 | 37.055 | 4.65x | 96.2% | +0.071 | 34 | 1657 |
| wide_globals | plain | 85.731 | 4.331 | 19.79x | 94.9% | +0.033 | 24 | 1120 |
| by_reference | plain | 64.162 | 3.051 | 21.03x | 93.5% | +0.055 | 31 | 1467 |
| by_reference | linecb | 85.868 | 104.457 | 0.82x | 93.5% | +0.075 | 31 | 1467 |
| handle_conversion | plain | 43.424 | 36.414 | 1.19x | 89.4% | +0.122 | 56 | 4751 |
| handle_conversion | linecb | 59.886 | 59.078 | 1.01x | 89.4% | +0.124 | 56 | 4751 |
| globals_compound | plain | 69.977 | 13.954 | 5.01x | 94.8% | +0.037 | 26 | 1174 |
| reference_return | plain | 69.849 | 47.061 | 1.48x | 91.8% | +0.043 | 19 | 909 |
| cast_heavy | plain | 1532.173 | 32.112 | 47.71x | 82.9% | +0.110 | 57 | 5040 |
| tick_spawn_vehicle | plain | 109.153 | 62.971 | 1.73x | 97.2% | +0.092 | 52 | 2572 |
| tick_spawn_vehicle | linecb | 99.089 | 112.981 | 0.88x | 97.2% | +0.128 | 52 | 2572 |
| tick_with_arithmetic | plain | 671.181 | 51.498 | 13.03x | 93.3% | +0.064 | 36 | 1596 |
| tick_with_switch | plain | 22.665 | 14.531 | 1.56x | 92.8% | +0.061 | 31 | 1543 |
| tick_with_state | plain | 25.803 | 12.482 | 2.07x | 92.0% | +0.095 | 39 | 3094 |
| many_short_ticks | plain | 27.369 | 25.259 | 1.08x | 88.4% | +0.060 | 25 | 1336 |
| many_short_ticks | fullcov | 33.488 | 31.158 | 1.07x | 94.2% | +0.057 | 26 | 1541 |
| script_object_loop | plain | 59.080 | 46.640 | 1.27x | 89.5% | +0.075 | 28 | 2006 |
| script_object_loop | linecb | 69.197 | 90.060 | 0.77x | 89.5% | +0.106 | 28 | 2006 |
| delegate_call | plain | 10.800 | 6.267 | 1.72x | 88.4% | +0.076 | 28 | 2032 |
| delegate_call | linecb | 13.640 | 20.113 | 0.68x | 88.4% | +0.080 | 28 | 2032 |
| delegate_call | fullcov | 10.108 | 8.818 | 1.15x | 94.2% | +0.071 | 30 | 2267 |
| int_divide | plain | 276.205 | 39.065 | 7.07x | 97.3% | +0.073 | 31 | 2281 |
| int_divide | intdiv | 222.378 | 32.454 | 6.85x | 96.8% | +0.075 | 31 | 1908 |
| unoptimized | plain | 22.530 | 1.561 | 14.44x | 94.8% | +0.112 | 71 | 4698 |
| unoptimized | noopt | 33.673 | 2.975 | 11.32x | 96.3% | +0.155 | 74 | 6242 |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **5.96x**, range **0.82x to 47.71x**. Instruction coverage median **93.3%** (82.9% to 97.4%). Build cost median **+0.055 ms**, worst **+0.154 ms**.
- **Line-callback (`linecb`) rows: 11.** Median **0.82x**, range **0.68x to 1.01x** (one row is now slightly above parity). Every statement is a hand-off point, so this is the per-block entry cost with little of the block left to amortise it.
- **Compute-heavy loops that never hand off** are the fast end: `cast_heavy` 47.71x (direct script-object refcount/addref fast path), `nested_loop` 28.28x, `many_locals` 25.40x, `expression_depth` 24.66x, `try_catch` 24.48x, `bitwise_shift` 21.68x, `int64_arith` 21.54x, `by_reference` 21.03x, `arith_int` 21.01x, `do_while_break` 20.21x.
- **Call-heavy and object-lifecycle scripts** improved with native callee continuation and direct script-object refcounting, but still sit at the low end: `native_calls` 1.92x, `generic_calls` 1.79x, `script_calls` 1.59x, `handles` 2.09x, `handle_guards` 2.58x, `script_object_loop` 1.27x, `handle_conversion` 1.19x; `try_catch_throwing` is the one row below parity at 0.82x.
- **`fullcov` rows** remain the evidence for keeping both translator `Options` flags off by default: several lose relative to their `plain` twins (`script_calls` 0.95x, `array_index` 0.85x, `recursion` 0.96x) while `native_calls` (1.92x) is the exception; `RET`/`Thiscall1` stay refused in the shipped configuration (`no translation: RET x226  Thiscall1 x5`).
- **Coverage:** the suite translated **197 distinct opcodes** and handed over **2** (`RET`, `Thiscall1`). The residual is still dominated by `RET` on call-heavy rows; `RET`/`Thiscall1` are deliberate refusals.
- **Reading a row:** both timing columns come from the same process, so ratios within one run are meaningful; absolute timings are not comparable across rebuilds because linking moves the interpreter's code. See the note below.

## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the menu configuration (`plain`). Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 21.01x | 32.16x | angelsea |
| arith_float | 18.43x | 10.95x | asjit |
| arith_double | 7.48x | 14.25x | angelsea |
| int64_arith | 21.54x | 20.30x | asjit |
| uint_arith | 6.86x | 5.95x | asjit |
| compare_branch | 18.79x | 5.29x | asjit |
| float_compare | 17.83x | 27.08x | angelsea |
| bitwise_shift | 21.68x | 19.75x | asjit |
| convert | 4.01x | 3.58x | asjit |
| nested_loop | 28.28x | 47.64x | angelsea |
| globals | 18.82x | 28.20x | angelsea |
| many_locals | 25.40x | 38.81x | angelsea |
| member_access | 2.13x | 2.50x | angelsea |
| handle_guards | 2.58x | 3.97x | angelsea |
| native_calls | 1.92x | 10.92x | angelsea |
| generic_calls | 1.79x | 1.57x | asjit |
| script_calls | 1.59x | 2.77x | angelsea |
| array_methods | 1.48x | 4.40x | angelsea |
| array_index | 1.76x | 4.17x | angelsea |
| string_build | 1.48x | 9.97x | angelsea |
| handles | 2.09x | 1.76x | asjit |
| handles_nocount | 16.36x | 24.96x | angelsea |
| value_objects | 5.96x | 5.32x | asjit |
| division | 5.35x | 17.42x | angelsea |
| pow_double | 1.82x | 1.44x | asjit |
| pow_int | 6.09x | 2.18x | asjit |
| switch_heavy | 2.21x | 5.56x | angelsea |
| bool_values | 10.42x | 22.24x | angelsea |
| short_circuit | 17.74x | 4.93x | asjit |
| expression_depth | 24.66x | 20.61x | asjit |
| recursion | 1.78x | 3.88x | angelsea |
| funcdef_callback | 2.13x | 1.98x | asjit |
| array_literal | 1.17x | 0.77x | asjit |
| dictionary_literal | 1.04x | 1.04x | asjit |
| try_catch | 24.48x | 46.90x | angelsea |
| try_catch_throwing | 0.82x | 0.94x | mismatch |
| string_compare | 1.67x | 8.61x | angelsea |
| dictionary_access | 1.12x | 1.38x | angelsea |
| do_while_break | 20.21x | 41.70x | angelsea |
| modulo | 7.89x | 6.84x | asjit |
| negation | 11.53x | 8.29x | asjit |
| float_division | 17.98x | 18.96x | angelsea |
| int64_bitwise | 14.19x | 29.82x | angelsea |
| convert_64 | 6.23x | 1.19x | mismatch |
| narrow_ints | 10.00x | 8.67x | asjit |
| handle_parameter | 2.31x | 2.70x | angelsea |
| increments | 11.69x | 9.91x | asjit |
| mixed_numeric | 4.65x | 4.12x | asjit |
| wide_globals | 19.79x | 24.87x | angelsea |
| by_reference | 21.03x | 32.16x | angelsea |
| handle_conversion | 1.19x | 1.96x | angelsea |
| globals_compound | 5.01x | 0.49x | asjit |
| reference_return | 1.48x | 4.34x | angelsea |
| cast_heavy | 47.71x | 1.03x | asjit |
| tick_spawn_vehicle | 1.73x | 8.74x | angelsea |
| tick_with_arithmetic | 13.03x | 12.23x | asjit |
| tick_with_switch | 1.56x | 5.50x | angelsea |
| tick_with_state | 2.07x | 6.46x | angelsea |
| many_short_ticks | 1.08x | 2.47x | angelsea |
| script_object_loop | 1.27x | 1.98x | angelsea |
| delegate_call | 1.72x | 1.24x | asjit |
| int_divide | 7.07x | 3.69x | mismatch |
| unoptimized | 14.44x | 13.41x | asjit |

### What the comparison shows

- **asjit is faster on 26 of the 60 comparable rows**, angelsea on 34. Median speedup is **5.65x** for asjit and **6.21x** for angelsea over their own interpreters.
- **Where asjit wins:** `cast_heavy` 46.5x relative advantage (direct script-object reference counting), `globals_compound` 10.1x, `short_circuit` 3.6x, `compare_branch` 3.55x, `pow_int` 2.8x, `arith_float` 1.68x, `array_literal` 1.52x, `negation` 1.39x, `delegate_call` 1.39x, and it is ahead on `pow_double`, `mixed_numeric`, `handles`, `value_objects`, `convert`, `increments`, `narrow_ints` and `tick_with_arithmetic`. Its callee-continuation path (`script_calls` 1.59x, `handle_guards` 2.58x) now closes much of the VM round-trip gap.
- **Where angelsea still wins:** native/system-call-heavy rows (`native_calls`, `generic_calls`, `string_build`, `string_compare`, `array_methods`, `tick_*`), where it emits direct native calls and elides marshalling while asjit still calls `CallSystemFunction`; and float heavy loops (`float_compare` 28x vs 17.8x in this run, `arith_double`). Its whole-function MIR register allocation still wins on `nested_loop`/`many_locals`/`globals`.
- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.
- **Compile cost:** angelsea eager compilation adds median **3.65 ms** per module (range **2.13-15.88 ms**) vs asjit median **+0.055 ms** (worst **+0.154 ms**).
- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the menu's engine never emits. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` turns on both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`).

The build includes value-register caching, register promotion for hot scalar frame variables (GPR and callee-saved/volatile XMM), post-compile in-place bytecode peepholes and jump threading (public API only), compare/branch fusion (integer and floating point), constant folding of immediate shifts/arithmetic, LEA-based additions, shared exit epilogues, a permanent Win64 home area, SIMD 16-byte inline copies, native callee continuation for script calls and constructors, and direct reference counting for script objects.

