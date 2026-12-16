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
| arith_int | plain | 314.886 | 39.826 | 7.91x | 89.1% | +0.033 | 17 | 757 |
| arith_int | linecb | 481.102 | 605.352 | 0.79x | 89.1% | +0.059 | 17 | 757 |
| arith_float | plain | 253.455 | 44.567 | 5.69x | 89.8% | +0.029 | 18 | 848 |
| arith_double | plain | 203.732 | 53.152 | 3.83x | 90.6% | +0.051 | 18 | 872 |
| int64_arith | plain | 138.365 | 58.509 | 2.36x | 91.5% | +0.048 | 19 | 911 |
| uint_arith | plain | 139.243 | 30.050 | 4.63x | 91.1% | +0.030 | 22 | 901 |
| compare_branch | plain | 303.490 | 38.043 | 7.98x | 91.5% | +0.039 | 24 | 1026 |
| float_compare | plain | 210.043 | 30.006 | 7.00x | 93.2% | +0.038 | 31 | 1263 |
| bitwise_shift | plain | 397.465 | 49.931 | 7.96x | 91.8% | +0.046 | 20 | 952 |
| convert | plain | 321.225 | 108.432 | 2.96x | 93.7% | +0.066 | 24 | 1156 |
| nested_loop | plain | 265.673 | 22.261 | 11.93x | 91.5% | +0.037 | 26 | 956 |
| globals | plain | 238.740 | 32.461 | 7.35x | 90.0% | +0.030 | 19 | 974 |
| many_locals | plain | 138.885 | 11.856 | 11.71x | 94.4% | +0.034 | 33 | 1365 |
| member_access | plain | 262.607 | 183.260 | 1.43x | 83.2% | +0.088 | 38 | 2693 |
| member_access | linecb | 333.217 | 414.772 | 0.80x | 83.2% | +0.115 | 38 | 2693 |
| handle_guards | plain | 123.608 | 72.110 | 1.71x | 81.9% | +0.072 | 33 | 2402 |
| native_calls | plain | 40.439 | 27.908 | 1.45x | 85.7% | +0.033 | 15 | 688 |
| native_calls | linecb | 51.477 | 68.973 | 0.75x | 85.7% | +0.045 | 15 | 688 |
| native_calls | fullcov | 49.203 | 27.000 | 1.82x | 91.4% | +0.026 | 17 | 726 |
| generic_calls | plain | 92.245 | 63.469 | 1.45x | 92.5% | +0.059 | 23 | 1153 |
| generic_calls | linecb | 110.181 | 127.643 | 0.86x | 92.5% | +0.059 | 23 | 1153 |
| script_calls | plain | 52.133 | 49.065 | 1.06x | 82.3% | +0.049 | 23 | 1054 |
| script_calls | linecb | 88.718 | 108.996 | 0.81x | 82.3% | +0.047 | 23 | 1054 |
| script_calls | fullcov | 51.251 | 70.907 | 0.72x | 88.7% | +0.068 | 24 | 1199 |
| array_methods | plain | 13.762 | 9.885 | 1.39x | 81.3% | +0.052 | 28 | 1803 |
| array_index | plain | 58.915 | 36.728 | 1.60x | 81.7% | +0.078 | 39 | 2160 |
| array_index | fullcov | 53.745 | 83.605 | 0.64x | 92.7% | +0.094 | 40 | 2566 |
| string_build | plain | 2.678 | 2.132 | 1.26x | 93.4% | +0.045 | 29 | 1581 |
| handles | plain | 186.874 | 162.518 | 1.15x | 83.8% | +0.111 | 45 | 4930 |
| handles_nocount | plain | 86.686 | 9.219 | 9.40x | 94.4% | +0.028 | 24 | 1956 |
| value_objects | plain | 155.770 | 65.995 | 2.36x | 95.6% | +0.079 | 28 | 2008 |
| division | plain | 59.804 | 17.568 | 3.40x | 90.0% | +0.009 | 18 | 867 |
| pow_double | plain | 43.297 | 23.916 | 1.81x | 93.3% | +0.049 | 24 | 1399 |
| pow_int | plain | 53.960 | 14.304 | 3.77x | 95.3% | +0.036 | 34 | 2021 |
| switch_heavy | plain | 76.906 | 50.871 | 1.51x | 89.9% | +0.072 | 30 | 1314 |
| bool_values | plain | 262.108 | 36.319 | 7.22x | 91.0% | +0.090 | 65 | 3237 |
| short_circuit | plain | 241.551 | 24.964 | 9.68x | 96.5% | +0.063 | 63 | 1814 |
| expression_depth | plain | 164.025 | 16.401 | 10.00x | 92.6% | +0.024 | 21 | 990 |
| recursion | plain | 51.235 | 48.234 | 1.06x | 87.8% | +0.052 | 26 | 1199 |
| recursion | fullcov | 53.257 | 61.446 | 0.87x | 91.9% | +0.052 | 28 | 1279 |
| funcdef_callback | plain | 43.432 | 32.839 | 1.32x | 89.8% | +0.074 | 31 | 2445 |
| array_literal | plain | 15.957 | 13.783 | 1.16x | 84.9% | +0.066 | 24 | 2132 |
| dictionary_literal | plain | 89.515 | 74.062 | 1.21x | 95.8% | +0.078 | 31 | 2688 |
| try_catch | plain | 5.991 | 0.507 | 11.81x | 87.0% | +0.014 | 22 | 850 |
| try_catch_throwing | plain | 71.782 | 92.940 | 0.77x | 81.2% | +0.070 | 29 | 2003 |
| string_compare | plain | 23.961 | 14.871 | 1.61x | 95.0% | +0.078 | 40 | 1974 |
| dictionary_access | plain | 124.458 | 118.834 | 1.05x | 96.8% | +0.084 | 52 | 3180 |
| do_while_break | plain | 87.993 | 6.451 | 13.64x | 94.0% | +0.029 | 34 | 1236 |
| modulo | plain | 48.861 | 10.941 | 4.47x | 94.0% | +0.123 | 25 | 1422 |
| negation | plain | 68.997 | 11.851 | 5.82x | 94.1% | +0.030 | 25 | 1234 |
| float_division | plain | 89.095 | 10.715 | 8.32x | 93.4% | +0.037 | 29 | 1260 |
| int64_bitwise | plain | 128.397 | 31.407 | 4.09x | 95.0% | +0.037 | 33 | 1424 |
| convert_64 | plain | 179.745 | 42.817 | 4.20x | 96.2% | +0.082 | 31 | 1851 |
| narrow_ints | plain | 145.772 | 26.315 | 5.54x | 96.3% | +0.047 | 34 | 1800 |
| handle_parameter | plain | 95.341 | 46.055 | 2.07x | 83.3% | +0.062 | 36 | 2736 |
| handle_parameter | linecb | 84.903 | 141.618 | 0.60x | 83.3% | +0.095 | 36 | 2736 |
| increments | plain | 122.605 | 16.222 | 7.56x | 95.9% | +0.037 | 39 | 1751 |
| mixed_numeric | plain | 124.480 | 40.417 | 3.08x | 95.2% | +0.062 | 34 | 1791 |
| wide_globals | plain | 55.189 | 6.118 | 9.02x | 93.6% | +0.016 | 24 | 1214 |
| by_reference | plain | 38.491 | 4.784 | 8.05x | 91.4% | +0.034 | 31 | 1482 |
| by_reference | linecb | 59.594 | 78.391 | 0.76x | 91.4% | +0.067 | 31 | 1482 |
| handle_conversion | plain | 50.657 | 51.447 | 0.98x | 83.1% | +0.097 | 56 | 4840 |
| handle_conversion | linecb | 46.793 | 58.291 | 0.80x | 83.1% | +0.127 | 56 | 4840 |
| globals_compound | plain | 46.889 | 14.552 | 3.22x | 93.5% | +0.030 | 26 | 1257 |
| reference_return | plain | 61.843 | 48.388 | 1.28x | 89.8% | +0.037 | 19 | 920 |
| cast_heavy | plain | 1497.516 | 1464.188 | 1.02x | 75.9% | +0.127 | 57 | 4819 |
| tick_spawn_vehicle | plain | 79.348 | 68.000 | 1.17x | 96.5% | +0.075 | 52 | 2872 |
| tick_spawn_vehicle | linecb | 93.084 | 105.430 | 0.88x | 96.5% | +0.084 | 52 | 2872 |
| tick_with_arithmetic | plain | 421.391 | 71.788 | 5.87x | 91.1% | +0.064 | 36 | 1646 |
| tick_with_switch | plain | 23.668 | 17.356 | 1.36x | 90.4% | +0.040 | 31 | 1595 |
| tick_with_state | plain | 20.048 | 13.342 | 1.50x | 89.3% | +0.060 | 39 | 3256 |
| many_short_ticks | plain | 23.940 | 23.270 | 1.03x | 84.1% | +0.048 | 25 | 1253 |
| many_short_ticks | fullcov | 23.891 | 34.650 | 0.69x | 89.9% | +0.064 | 26 | 1398 |
| script_object_loop | plain | 55.983 | 51.431 | 1.09x | 85.3% | +0.086 | 28 | 1888 |
| script_object_loop | linecb | 64.968 | 75.251 | 0.86x | 85.3% | +0.063 | 28 | 1888 |
| delegate_call | plain | 7.967 | 6.269 | 1.27x | 83.7% | +0.053 | 28 | 1947 |
| delegate_call | linecb | 10.501 | 15.615 | 0.67x | 83.7% | +0.062 | 28 | 1947 |
| delegate_call | fullcov | 7.823 | 8.061 | 0.97x | 89.5% | +0.055 | 30 | 2111 |
| int_divide | plain | 255.332 | 44.841 | 5.69x | 96.7% | +0.064 | 31 | 2548 |
| int_divide | intdiv | 159.805 | 32.708 | 4.89x | 96.0% | +0.057 | 31 | 2161 |
| unoptimized | plain | 15.587 | 2.751 | 5.67x | 93.5% | +0.093 | 71 | 5281 |
| unoptimized | noopt | 25.193 | 4.329 | 5.82x | 95.4% | +0.137 | 74 | 6946 |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **3.08x**, range **0.77x to 13.64x**. Instruction coverage median **91.5%**. Build cost median **+0.051 ms**, worst **+0.127 ms**.
- **Line-callback (`linecb`) rows: 11.** Median **0.80x**, range **0.60x to 0.88x**. Every statement is a hand-off point, so this is the per-block entry cost with little of the block left to amortise it.
- **Compute-heavy loops that never hand off** are the fastest rows: `do_while_break` 13.64x, `nested_loop` 11.93x, `try_catch` 11.81x, `many_locals` 11.71x, `expression_depth` 10.00x, `short_circuit` 9.68x, `handles_nocount` 9.40x, `wide_globals` 9.02x.
- **Call-heavy and object-lifecycle scripts** are the slow end: median speedup is still around 1-2x for call-heavy rows (`script_calls` 1.06x, `native_calls` 1.45x, `generic_calls` 1.45x), while object construction/destruction, casts and handle conversions remain near parity or slightly below it (`handle_conversion` 0.98x, `cast_heavy` 1.02x, `try_catch_throwing` 0.77x). These instructions still hand back to the interpreter or pay a runtime helper call.
- **`fullcov` rows** (both translator `Options` enabled) remain the evidence for keeping both flags off by default: five of six rows lose relative to their `plain` twins, and the pair `Thiscall1`/`RET` stays refused in the shipped configuration (`no translation: RET x226  Thiscall1 x5` across the suite).
- **Coverage:** the suite translated **197 distinct opcodes** and handed over **2** (`RET`, `Thiscall1`). In the default configuration instruction coverage per row ranges 75.9% to 96.5%, median **91.5%**; the residual is still dominated by `RET` on call-heavy rows.
- **Reading a row:** both timing columns come from the same process, so ratios within one run are meaningful; absolute timings are not comparable across rebuilds because linking moves the interpreter's code (the interpreted column can shift tens of percent from a change that does not touch it). Run-to-run spread inside one binary is small; a few percent on one row is not a result.

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the menu's engine never emits. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` turns on both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`).

## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit) (commit `680351af`, the maintained MIR-based fork of angelsea). The comparison uses the same 63 workload scripts, the same host bindings and the same AngelScript 2.38.0 source (angelsea was built from its own CMake against this repository's SDK source so the interpreter is identical rather than 2.39.0). Both were built in Release with MSVC 19.51 on the same machine.

Method differences kept as each project configures itself: angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` set and eager compilation, and its default `JitConfig` (`mir_optimization_level = 2`, its experimental direct-call paths on, `hack_ignore_suspend = true`, `hack_ignore_exceptions = true`). asjit runs the menu configuration (`plain`): line cues on, JIT compilation during module build, all defaults. Both arms use `asEP_DISABLE_INTEGER_DIVISION` matching the menu. Each column is the speedup of that JIT over the interpreter in the same process; 5 repetitions per arm, fastest reported, with two warm-up runs.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 7.54x | 33.34x | angelsea |
| arith_float | 5.45x | 11.28x | angelsea |
| arith_double | 3.69x | 12.58x | angelsea |
| int64_arith | 2.24x | 17.02x | angelsea |
| uint_arith | 4.57x | 6.11x | angelsea |
| compare_branch | 8.25x | 5.21x | asjit |
| float_compare | 6.55x | 28.29x | angelsea |
| bitwise_shift | 7.83x | 18.86x | angelsea |
| convert | 2.85x | 3.21x | angelsea |
| nested_loop | 11.81x | 55.40x | angelsea |
| globals | 8.64x | 39.14x | angelsea |
| many_locals | 11.19x | 38.98x | angelsea |
| member_access | 1.40x | 2.90x | angelsea |
| handle_guards | 1.67x | 3.74x | angelsea |
| native_calls | 1.48x | 12.66x | angelsea |
| generic_calls | 1.44x | 1.58x | angelsea |
| script_calls | 1.04x | 2.75x | angelsea |
| array_methods | 1.28x | 4.24x | angelsea |
| array_index | 1.40x | 4.54x | angelsea |
| string_build | 1.30x | 5.42x | angelsea |
| handles | 1.16x | 1.75x | angelsea |
| handles_nocount | 9.57x | 21.97x | angelsea |
| value_objects | 2.96x | 5.14x | angelsea |
| division | 3.17x | 17.23x | angelsea |
| pow_double | 1.74x | 1.77x | angelsea |
| pow_int | 3.72x | 1.65x | asjit |
| switch_heavy | 1.56x | 5.51x | angelsea |
| bool_values | 6.91x | 21.91x | angelsea |
| short_circuit | 9.62x | 5.22x | asjit |
| expression_depth | 9.44x | 20.50x | angelsea |
| recursion | 1.22x | 3.83x | angelsea |
| funcdef_callback | 1.38x | 1.91x | angelsea |
| array_literal | 1.11x | 0.73x | asjit |
| dictionary_literal | 1.00x | 1.03x | angelsea |
| try_catch | 11.21x | 43.22x | angelsea |
| try_catch_throwing | 0.80x | 0.95x | mismatch |
| string_compare | 1.43x | 6.84x | angelsea |
| dictionary_access | 1.03x | 1.36x | angelsea |
| do_while_break | 12.74x | 40.22x | angelsea |
| modulo | 4.73x | 5.73x | angelsea |
| negation | 5.86x | 7.91x | angelsea |
| float_division | 8.04x | 18.33x | angelsea |
| int64_bitwise | 3.81x | 29.69x | angelsea |
| convert_64 | 4.26x | 0.96x | mismatch |
| narrow_ints | 5.39x | 8.34x | angelsea |
| handle_parameter | 1.55x | 2.88x | angelsea |
| increments | 7.13x | 9.68x | angelsea |
| mixed_numeric | 3.49x | 4.07x | angelsea |
| wide_globals | 8.42x | 36.78x | angelsea |
| by_reference | 7.83x | 48.24x | angelsea |
| handle_conversion | 1.00x | 1.61x | angelsea |
| globals_compound | 3.13x | 0.46x | asjit |
| reference_return | 1.38x | 4.28x | angelsea |
| cast_heavy | 1.02x | 1.04x | angelsea |
| tick_spawn_vehicle | 1.17x | 8.57x | angelsea |
| tick_with_arithmetic | 5.64x | 11.63x | angelsea |
| tick_with_switch | 1.18x | 5.42x | angelsea |
| tick_with_state | 1.51x | 6.20x | angelsea |
| many_short_ticks | 1.00x | 3.39x | angelsea |
| script_object_loop | 1.12x | 1.75x | angelsea |
| delegate_call | 1.22x | 1.24x | angelsea |
| int_divide | 5.49x | 4.67x | mismatch |
| unoptimized | 5.23x | 14.19x | angelsea |

### What the comparison shows

- **angelsea is faster on 55 of the 60 comparable rows**; asjit is faster on 5 (compare_branch, pow_int, short_circuit, array_literal, globals_compound). The median speedup is **3.05x** for asjit and **5.62x** for angelsea over their own interpreters (the asjit median here is over the same 60 rows, not the 63-row 3.08x figure above).
- **Where angelsea wins most:** numeric loops and locals. It promotes frame variables into registers and compiles whole functions through MIR, which shows up as 30-55x on `nested_loop`, `do_while_break`, `try_catch`, `globals`, `many_locals`, `by_reference` and 15-30x on `arith_int`, `int64_arith`, `int64_bitwise`, `float_compare`. It also wins decisively on native-call loops (`native_calls` 12.66x vs 1.48x) because it emits direct calls into native functions and elides stack argument marshalling where asjit still calls `CallSystemFunction`.
- **Where asjit is competitive or ahead:** `globals_compound` (3.13x vs 0.46x), `pow_int` (3.72x vs 1.65x), `short_circuit` (9.62x vs 5.22x), `compare_branch` (8.25x vs 5.21x) and `array_literal` (1.11x vs 0.73x). Read-through and short-circuit branches are where asjit's per-instruction native blocks and flags fusion hold up; `globals_compound` shows angelsea falling below the interpreter on that shape.
- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` produced different output from the interpreter in this harness (marked `mismatch` above). asjit matched the interpreter on all three. This is a practical difference between an alpha-quality MIR JIT with aggressive direct-call default hacks and asjit's hand-written coverage, and it is why its ratios there are not counted in the comparison summary.
- **Compile cost:** angelsea's eager compilation adds a median **3.28 ms** per module build (range **2.07-14.95 ms**) in this suite, against asjit's median **+0.048 ms** (worst +0.123 ms). That is the price of MIR compiling whole functions; asjit emits per-instruction native blocks in a fraction of a millisecond.
- **Configuration caveat:** asjit's `plain` rows above keep line cues and preserve suspension/line-callback and exception semantics; angelsea's benchmark configuration removes line cues and turns on `hack_ignore_suspend` and `hack_ignore_exceptions`, and its experimental direct-call paths are enabled by default. Part of the gap on statement-heavy scripts is that difference in semantics, not only code quality.
