# asjit benchmarks

Results from `asjit_bench` on the current build. The benchmark compares the same script on two engines that differ only in whether `asjit::Attach` was called; the interpreter is the same in both arms, so the ratio is the JIT's effect.

## Environment

- Release build, MSVC 19.51 (1951)
- AMD Ryzen 7 9800X3D, Windows 11
- Four independent runs of the same binary: three with 7 repetitions per arm and one with 15 (36 timed repetitions per arm per row); each run had two untimed warm-up runs per arm
- Per row, Interp ms and JIT ms are the fastest observed for each arm across all four runs, Speedup is their ratio, and Build ±ms is the median of the four per-run build deltas
- Exit status 0 on all four runs: every row passed both arm-agreement and compiled-entry checks

## Results

| Workload | Cfg | Interp ms | JIT ms | Speedup | Instr cov | Build ±ms | Blocks | Code B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| arith_int | plain | 462.050 | 22.254 | 20.76x | 91.3% | +0.016 | 17 | 733 |
| arith_int | linecb | 619.861 | 735.826 | 0.84x | 91.3% | +0.042 | 17 | 733 |
| arith_float | plain | 355.328 | 19.302 | 18.41x | 91.8% | +0.009 | 18 | 875 |
| arith_double | plain | 309.153 | 40.704 | 7.60x | 92.5% | +0.026 | 18 | 910 |
| int64_arith | plain | 200.595 | 9.182 | 21.85x | 93.2% | +0.004 | 19 | 876 |
| uint_arith | plain | 187.133 | 26.965 | 6.94x | 92.9% | +0.016 | 22 | 858 |
| compare_branch | plain | 429.168 | 22.512 | 19.06x | 93.2% | +0.013 | 24 | 954 |
| float_compare | plain | 310.369 | 17.440 | 17.80x | 94.6% | +0.018 | 31 | 1176 |
| bitwise_shift | plain | 559.388 | 25.977 | 21.53x | 93.4% | +0.012 | 20 | 864 |
| convert | plain | 425.468 | 104.994 | 4.05x | 94.9% | +0.045 | 24 | 1083 |
| nested_loop | plain | 381.365 | 13.395 | 28.47x | 93.2% | +0.008 | 26 | 907 |
| globals | plain | 353.094 | 18.862 | 18.72x | 92.0% | +0.010 | 19 | 920 |
| many_locals | plain | 196.407 | 7.789 | 25.22x | 95.5% | +0.001 | 33 | 1236 |
| member_access | plain | 336.847 | 155.017 | 2.17x | 87.8% | +0.062 | 38 | 2770 |
| member_access | linecb | 401.919 | 475.283 | 0.85x | 87.8% | +0.059 | 38 | 2770 |
| handle_guards | plain | 165.566 | 64.848 | 2.55x | 86.7% | +0.052 | 33 | 2434 |
| native_calls | plain | 46.519 | 24.122 | 1.93x | 88.6% | +0.012 | 15 | 670 |
| native_calls | linecb | 56.339 | 72.595 | 0.78x | 88.6% | +0.034 | 15 | 670 |
| native_calls | fullcov | 45.823 | 23.937 | 1.91x | 94.3% | +0.018 | 17 | 738 |
| generic_calls | plain | 101.873 | 56.511 | 1.80x | 94.0% | +0.032 | 23 | 1077 |
| generic_calls | linecb | 116.133 | 135.155 | 0.86x | 94.0% | +0.042 | 23 | 1077 |
| script_calls | plain | 64.977 | 40.962 | 1.59x | 87.1% | +0.024 | 23 | 1128 |
| script_calls | linecb | 82.355 | 118.145 | 0.70x | 87.1% | +0.041 | 23 | 1128 |
| script_calls | fullcov | 66.492 | 68.350 | 0.97x | 93.5% | +0.043 | 24 | 1323 |
| array_methods | plain | 13.158 | 8.976 | 1.47x | 84.0% | +0.027 | 28 | 1872 |
| array_index | plain | 64.737 | 37.362 | 1.73x | 83.5% | +0.034 | 39 | 2153 |
| array_index | fullcov | 66.052 | 76.010 | 0.87x | 94.5% | +0.062 | 40 | 2614 |
| string_build | plain | 2.941 | 2.019 | 1.46x | 94.7% | +0.025 | 29 | 1510 |
| handles | plain | 207.516 | 114.056 | 1.82x | 88.1% | +0.078 | 45 | 4784 |
| handles_nocount | plain | 135.679 | 8.544 | 15.88x | 95.5% | +0.004 | 24 | 1820 |
| value_objects | plain | 194.461 | 39.369 | 4.94x | 96.5% | +0.030 | 28 | 1892 |
| division | plain | 86.253 | 16.434 | 5.25x | 92.0% | +0.010 | 18 | 884 |
| pow_double | plain | 43.077 | 23.717 | 1.82x | 94.7% | +0.039 | 24 | 1305 |
| pow_int | plain | 72.317 | 12.211 | 5.92x | 96.3% | +0.018 | 34 | 1802 |
| switch_heavy | plain | 93.250 | 33.106 | 2.82x | 92.4% | +0.034 | 30 | 1244 |
| bool_values | plain | 350.095 | 35.484 | 9.87x | 93.6% | +0.049 | 65 | 3021 |
| short_circuit | plain | 308.500 | 17.990 | 17.15x | 97.2% | +0.018 | 63 | 1612 |
| expression_depth | plain | 214.270 | 8.960 | 23.91x | 94.1% | +0.002 | 21 | 898 |
| recursion | plain | 62.346 | 35.564 | 1.75x | 91.9% | +0.022 | 26 | 1256 |
| recursion | fullcov | 62.788 | 59.627 | 1.05x | 96.0% | +0.046 | 28 | 1414 |
| funcdef_callback | plain | 48.600 | 31.768 | 1.53x | 91.8% | +0.034 | 31 | 2388 |
| array_literal | plain | 16.554 | 14.914 | 1.11x | 86.8% | +0.034 | 24 | 2164 |
| dictionary_literal | plain | 72.339 | 68.929 | 1.05x | 96.6% | +0.059 | 31 | 2609 |
| try_catch | plain | 8.895 | 0.369 | 24.11x | 88.9% | -0.011 | 22 | 789 |
| try_catch_throwing | plain | 81.946 | 101.688 | 0.81x | 83.3% | +0.052 | 29 | 2038 |
| string_compare | plain | 22.467 | 12.938 | 1.74x | 96.0% | +0.027 | 40 | 1850 |
| dictionary_access | plain | 123.864 | 109.637 | 1.13x | 97.4% | +0.046 | 52 | 2947 |
| do_while_break | plain | 99.717 | 4.706 | 21.19x | 95.2% | +0.003 | 34 | 1145 |
| modulo | plain | 72.385 | 9.800 | 7.39x | 95.2% | +0.007 | 25 | 1326 |
| negation | plain | 104.656 | 9.463 | 11.06x | 95.3% | +0.007 | 25 | 1197 |
| float_division | plain | 119.304 | 6.671 | 17.88x | 94.7% | +0.005 | 29 | 1172 |
| int64_bitwise | plain | 172.324 | 12.713 | 13.55x | 96.0% | +0.006 | 33 | 1311 |
| convert_64 | plain | 236.054 | 38.864 | 6.07x | 97.0% | +0.034 | 31 | 1699 |
| narrow_ints | plain | 217.625 | 22.727 | 9.58x | 97.0% | +0.015 | 34 | 1654 |
| handle_parameter | plain | 82.088 | 34.923 | 2.35x | 87.7% | +0.031 | 36 | 2702 |
| handle_parameter | linecb | 100.239 | 120.673 | 0.83x | 87.7% | +0.059 | 36 | 2702 |
| increments | plain | 178.478 | 15.776 | 11.31x | 96.7% | +0.012 | 39 | 1603 |
| mixed_numeric | plain | 161.620 | 36.813 | 4.39x | 96.2% | +0.021 | 34 | 1657 |
| wide_globals | plain | 81.283 | 4.266 | 19.05x | 94.9% | -0.005 | 24 | 1120 |
| by_reference | plain | 60.245 | 2.998 | 20.10x | 93.5% | -0.005 | 31 | 1467 |
| by_reference | linecb | 81.181 | 100.476 | 0.81x | 93.5% | +0.052 | 31 | 1467 |
| handle_conversion | plain | 40.839 | 37.850 | 1.08x | 89.4% | +0.066 | 56 | 4751 |
| handle_conversion | linecb | 48.610 | 56.135 | 0.87x | 89.4% | +0.070 | 56 | 4751 |
| globals_compound | plain | 66.795 | 13.425 | 4.98x | 94.8% | +0.012 | 26 | 1174 |
| reference_return | plain | 65.009 | 44.975 | 1.45x | 91.8% | +0.038 | 19 | 909 |
| cast_heavy | plain | 1453.041 | 30.553 | 47.56x | 82.9% | +0.054 | 57 | 5040 |
| tick_spawn_vehicle | plain | 82.186 | 60.458 | 1.36x | 97.2% | +0.045 | 52 | 2572 |
| tick_spawn_vehicle | linecb | 94.936 | 105.778 | 0.90x | 97.2% | +0.051 | 52 | 2572 |
| tick_with_arithmetic | plain | 622.612 | 50.467 | 12.34x | 93.3% | +0.033 | 36 | 1596 |
| tick_with_switch | plain | 21.311 | 13.864 | 1.54x | 92.8% | +0.029 | 31 | 1522 |
| tick_with_state | plain | 24.579 | 12.610 | 1.95x | 92.0% | +0.038 | 39 | 3094 |
| many_short_ticks | plain | 26.008 | 20.972 | 1.24x | 88.4% | +0.030 | 25 | 1336 |
| many_short_ticks | fullcov | 25.878 | 29.416 | 0.88x | 94.2% | +0.031 | 26 | 1541 |
| script_object_loop | plain | 56.281 | 44.123 | 1.28x | 89.5% | +0.051 | 28 | 2006 |
| script_object_loop | linecb | 67.353 | 81.102 | 0.83x | 89.5% | +0.051 | 28 | 2006 |
| delegate_call | plain | 9.832 | 5.947 | 1.65x | 88.4% | +0.026 | 28 | 2032 |
| delegate_call | linecb | 12.564 | 18.881 | 0.67x | 88.4% | +0.039 | 28 | 2032 |
| delegate_call | fullcov | 10.215 | 8.838 | 1.16x | 94.2% | +0.038 | 30 | 2267 |
| int_divide | plain | 260.959 | 37.800 | 6.90x | 97.3% | +0.032 | 31 | 2245 |
| int_divide | intdiv | 209.127 | 25.340 | 8.25x | 96.8% | +0.031 | 31 | 1872 |
| unoptimized | plain | 20.637 | 1.601 | 12.89x | 94.8% | +0.033 | 71 | 4712 |
| unoptimized | noopt | 32.218 | 2.771 | 11.63x | 96.3% | +0.061 | 74 | 6259 |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **5.25x**, range **0.81x to 47.56x**. Instruction coverage median **93.3%** (82.9% to 97.4%). Build cost median **+0.031 ms**, worst **+0.078 ms**.
- **Line-callback (`linecb`) rows: 11.** Median **0.83x**, range **0.67x to 0.90x**. Every statement is a hand-off point, so this is the per-block entry cost with little of the block left to amortise it.
- **Compute-heavy loops that never hand off** are the fast end: `cast_heavy` 47.56x (direct script-object refcount/addref fast path), `nested_loop` 28.47x, `many_locals` 25.22x, `try_catch` 24.11x, `expression_depth` 23.91x, `int64_arith` 21.85x, `bitwise_shift` 21.53x, `do_while_break` 21.19x, `arith_int` 20.76x, `by_reference` 20.10x.
- **Call-heavy and object-lifecycle scripts** improved with native callee continuation and direct script-object refcounting, but still sit at the low end: `native_calls` 1.93x, `generic_calls` 1.80x, `script_calls` 1.59x, `handles` 1.82x, `handle_guards` 2.55x, `script_object_loop` 1.28x, `handle_conversion` 1.08x; `try_catch_throwing` is the row below parity at 0.81x.
- **`fullcov` rows** remain the evidence for keeping both translator `Options` flags off by default: several lose relative to their `plain` twins (`script_calls` 0.97x, `array_index` 0.87x, `many_short_ticks` 0.88x) while `native_calls` (1.91x) and `delegate_call` (1.16x) are exceptions; `RET`/`Thiscall1` stay refused in the shipped configuration (`no translation: RET x226  Thiscall1 x5`).
- **Coverage:** the suite translated **197 distinct opcodes** and handed over **2** (`RET`, `Thiscall1`). The residual is still dominated by `RET` on call-heavy rows; `RET`/`Thiscall1` are deliberate refusals.
- **Reading a row:** both timing columns come from the same binary, but ratios move with interpreter code layout and machine state across rebuilds and runs. The pooled four-run figures reduce scheduling noise; absolute timings are not portable. See the note below.

## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the menu configuration (`plain`). Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 20.76x | 32.16x | angelsea |
| arith_float | 18.41x | 10.95x | asjit |
| arith_double | 7.60x | 14.25x | angelsea |
| int64_arith | 21.85x | 20.30x | asjit |
| uint_arith | 6.94x | 5.95x | asjit |
| compare_branch | 19.06x | 5.29x | asjit |
| float_compare | 17.80x | 27.08x | angelsea |
| bitwise_shift | 21.53x | 19.75x | asjit |
| convert | 4.05x | 3.58x | asjit |
| nested_loop | 28.47x | 47.64x | angelsea |
| globals | 18.72x | 28.20x | angelsea |
| many_locals | 25.22x | 38.81x | angelsea |
| member_access | 2.17x | 2.50x | angelsea |
| handle_guards | 2.55x | 3.97x | angelsea |
| native_calls | 1.93x | 10.92x | angelsea |
| generic_calls | 1.80x | 1.57x | asjit |
| script_calls | 1.59x | 2.77x | angelsea |
| array_methods | 1.47x | 4.40x | angelsea |
| array_index | 1.73x | 4.17x | angelsea |
| string_build | 1.46x | 9.97x | angelsea |
| handles | 1.82x | 1.76x | asjit |
| handles_nocount | 15.88x | 24.96x | angelsea |
| value_objects | 4.94x | 5.32x | angelsea |
| division | 5.25x | 17.42x | angelsea |
| pow_double | 1.82x | 1.44x | asjit |
| pow_int | 5.92x | 2.18x | asjit |
| switch_heavy | 2.82x | 5.56x | angelsea |
| bool_values | 9.87x | 22.24x | angelsea |
| short_circuit | 17.15x | 4.93x | asjit |
| expression_depth | 23.91x | 20.61x | asjit |
| recursion | 1.75x | 3.88x | angelsea |
| funcdef_callback | 1.53x | 1.98x | angelsea |
| array_literal | 1.11x | 0.77x | asjit |
| dictionary_literal | 1.05x | 1.04x | asjit |
| try_catch | 24.11x | 46.90x | angelsea |
| try_catch_throwing | 0.81x | 0.94x | mismatch |
| string_compare | 1.74x | 8.61x | angelsea |
| dictionary_access | 1.13x | 1.38x | angelsea |
| do_while_break | 21.19x | 41.70x | angelsea |
| modulo | 7.39x | 6.84x | asjit |
| negation | 11.06x | 8.29x | asjit |
| float_division | 17.88x | 18.96x | angelsea |
| int64_bitwise | 13.55x | 29.82x | angelsea |
| convert_64 | 6.07x | 1.19x | mismatch |
| narrow_ints | 9.58x | 8.67x | asjit |
| handle_parameter | 2.35x | 2.70x | angelsea |
| increments | 11.31x | 9.91x | asjit |
| mixed_numeric | 4.39x | 4.12x | asjit |
| wide_globals | 19.05x | 24.87x | angelsea |
| by_reference | 20.10x | 32.16x | angelsea |
| handle_conversion | 1.08x | 1.96x | angelsea |
| globals_compound | 4.98x | 0.49x | asjit |
| reference_return | 1.45x | 4.34x | angelsea |
| cast_heavy | 47.56x | 1.03x | asjit |
| tick_spawn_vehicle | 1.36x | 8.74x | angelsea |
| tick_with_arithmetic | 12.34x | 12.23x | asjit |
| tick_with_switch | 1.54x | 5.50x | angelsea |
| tick_with_state | 1.95x | 6.46x | angelsea |
| many_short_ticks | 1.24x | 2.47x | angelsea |
| script_object_loop | 1.28x | 1.98x | angelsea |
| delegate_call | 1.65x | 1.24x | asjit |
| int_divide | 6.90x | 3.69x | mismatch |
| unoptimized | 12.89x | 13.41x | angelsea |

### What the comparison shows

- **asjit is faster on 23 of the 60 comparable rows**, angelsea on 37. Median speedup is **5.12x** for asjit and **6.21x** for angelsea over their own interpreters.
- **Where asjit wins:** `cast_heavy` 46.2x relative advantage (direct script-object reference counting), `globals_compound` 10.2x, `compare_branch` 3.60x, `short_circuit` 3.48x, `pow_int` 2.72x, `arith_float` 1.68x, `array_literal` 1.44x, `negation` 1.33x, `delegate_call` 1.33x, `pow_double` 1.26x, and it is ahead on `int64_arith`, `bitwise_shift`, `expression_depth`, `convert`, `mixed_numeric`, `increments`, `narrow_ints`, `handles`, `dictionary_literal` and `tick_with_arithmetic`. Its callee-continuation path (`script_calls` 1.59x, `handle_guards` 2.55x) closes much of the VM round-trip gap.
- **Where angelsea still wins:** native/system-call-heavy rows (`native_calls`, `generic_calls`, `string_build`, `string_compare`, `array_methods`, `tick_*`), where it emits direct native calls and elides marshalling while asjit still calls `CallSystemFunction`; and float heavy loops (`float_compare` 27.08x vs 17.80x in this run, `arith_double`). Its whole-function MIR register allocation still wins on `nested_loop`/`many_locals`/`globals`.
- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.
- **Compile cost:** angelsea eager compilation adds median **3.65 ms** per module (range **2.13-15.88 ms**) vs asjit median **+0.031 ms** (worst **+0.078 ms**).
- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the menu's engine never emits. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` turns on both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`).

The build includes value-register caching, register promotion for hot scalar frame variables (GPR and callee-saved/volatile XMM), post-compile in-place bytecode peepholes and jump threading (public API only), compare/branch fusion (integer and floating point), constant folding of immediate shifts/arithmetic and constant-divisor division/modulo into multiply-shift sequences, LEA-based additions, shared exit epilogues, a permanent Win64 home area, SIMD 16-byte inline copies and small inline zeroing, native callee continuation for script calls and constructors, and direct reference counting for script objects. Build times also reuse per-thread translation scratch buffers, merge promotion analysis into the bytecode walk, and avoid copying compile-result arrays.

