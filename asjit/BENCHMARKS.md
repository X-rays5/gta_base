# asjit benchmarks

Results from `asjit_bench` on the current build. The benchmark compares the same script on two engines that differ only in whether `asjit::Attach` was called; the interpreter is the same in both arms, so the ratio is the JIT's effect.

## Environment

- Release build, MSVC 19.51 (1951)
- AMD Ryzen 7 9800X3D, Windows 11
- Two independent runs of the same binary: one with 15 repetitions per arm and one with 7 (22 timed repetitions per arm per row); each run had two untimed warm-up runs per arm
- Per row, Interp ms and JIT ms are the fastest observed for each arm across both runs, Speedup is their ratio, and Build ±ms is the median of the two per-run build deltas
- Exit status 0 on both runs: every row passed both arm-agreement and compiled-entry checks

## Results

| Workload | Cfg | Interp ms | JIT ms | Speedup | Instr cov | Build ±ms | Blocks | Code B |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| arith_int | plain | 506.238 | 17.189 | 29.45x | 91.3% | +0.010 | 17 | 708 |
| arith_int | linecb | 664.866 | 718.832 | 0.92x | 91.3% | +0.041 | 17 | 708 |
| arith_float | plain | 383.990 | 15.199 | 25.26x | 91.8% | +0.012 | 18 | 828 |
| arith_double | plain | 323.563 | 11.370 | 28.46x | 92.5% | +0.008 | 18 | 826 |
| int64_arith | plain | 214.763 | 7.527 | 28.53x | 93.2% | +0.003 | 19 | 826 |
| uint_arith | plain | 194.786 | 27.171 | 7.17x | 92.9% | +0.025 | 22 | 851 |
| compare_branch | plain | 457.533 | 25.085 | 18.24x | 93.2% | +0.019 | 24 | 930 |
| float_compare | plain | 335.825 | 13.978 | 24.03x | 94.6% | +0.009 | 31 | 1108 |
| bitwise_shift | plain | 595.929 | 22.797 | 26.14x | 93.4% | +0.010 | 20 | 865 |
| convert | plain | 448.752 | 20.683 | 21.70x | 94.9% | +0.025 | 24 | 1060 |
| nested_loop | plain | 403.373 | 13.475 | 29.93x | 93.2% | +0.006 | 26 | 885 |
| globals | plain | 374.527 | 12.908 | 29.02x | 92.0% | +0.010 | 19 | 883 |
| many_locals | plain | 209.544 | 7.791 | 26.90x | 95.5% | +0.007 | 33 | 1231 |
| member_access | plain | 355.399 | 154.765 | 2.30x | 87.8% | +0.070 | 38 | 2465 |
| member_access | linecb | 432.044 | 498.813 | 0.87x | 87.8% | +0.067 | 38 | 2465 |
| handle_guards | plain | 177.933 | 61.615 | 2.89x | 86.7% | +0.062 | 33 | 2298 |
| native_calls | plain | 48.958 | 26.150 | 1.87x | 88.6% | +0.017 | 15 | 655 |
| native_calls | linecb | 60.821 | 76.681 | 0.79x | 88.6% | +0.033 | 15 | 655 |
| native_calls | fullcov | 48.481 | 25.131 | 1.93x | 94.3% | +0.023 | 17 | 719 |
| generic_calls | plain | 109.719 | 59.841 | 1.83x | 94.0% | +0.028 | 23 | 1053 |
| generic_calls | linecb | 122.667 | 145.188 | 0.84x | 94.0% | +0.041 | 23 | 1053 |
| script_calls | plain | 69.126 | 40.594 | 1.70x | 87.1% | +0.046 | 23 | 1122 |
| script_calls | linecb | 90.752 | 126.414 | 0.72x | 87.1% | +0.045 | 23 | 1122 |
| script_calls | fullcov | 72.177 | 69.751 | 1.03x | 93.5% | +0.042 | 24 | 1315 |
| array_methods | plain | 13.944 | 10.014 | 1.39x | 84.0% | +0.040 | 28 | 1832 |
| array_index | plain | 70.635 | 39.611 | 1.78x | 83.5% | +0.044 | 39 | 2122 |
| array_index | fullcov | 72.776 | 82.986 | 0.88x | 94.5% | +0.063 | 40 | 2571 |
| string_build | plain | 3.003 | 1.981 | 1.52x | 94.7% | +0.023 | 29 | 1496 |
| handles | plain | 230.029 | 114.478 | 2.01x | 88.1% | +0.078 | 45 | 4517 |
| handles_nocount | plain | 144.513 | 8.738 | 16.54x | 95.5% | +0.017 | 24 | 1795 |
| value_objects | plain | 217.417 | 42.255 | 5.15x | 96.5% | +0.033 | 28 | 1719 |
| division | plain | 98.576 | 15.412 | 6.40x | 92.0% | +0.022 | 18 | 814 |
| pow_double | plain | 46.056 | 23.974 | 1.92x | 94.7% | +0.026 | 24 | 1261 |
| pow_int | plain | 81.105 | 12.524 | 6.48x | 96.3% | -0.009 | 34 | 1782 |
| switch_heavy | plain | 97.416 | 31.960 | 3.05x | 92.4% | +0.021 | 30 | 1234 |
| bool_values | plain | 382.416 | 35.939 | 10.64x | 93.6% | +0.039 | 65 | 2945 |
| short_circuit | plain | 337.695 | 17.437 | 19.37x | 97.2% | +0.039 | 63 | 1590 |
| expression_depth | plain | 226.484 | 8.702 | 26.03x | 94.1% | -0.003 | 21 | 886 |
| recursion | plain | 66.670 | 34.011 | 1.96x | 91.9% | +0.046 | 26 | 1220 |
| recursion | fullcov | 66.808 | 59.191 | 1.13x | 96.0% | +0.037 | 28 | 1370 |
| funcdef_callback | plain | 51.355 | 31.705 | 1.62x | 91.8% | +0.027 | 31 | 2368 |
| array_literal | plain | 16.946 | 14.829 | 1.14x | 86.8% | +0.054 | 24 | 2099 |
| dictionary_literal | plain | 77.713 | 73.367 | 1.06x | 96.6% | +0.042 | 31 | 2562 |
| try_catch | plain | 9.157 | 0.369 | 24.82x | 88.9% | -0.018 | 22 | 783 |
| try_catch_throwing | plain | 88.522 | 109.152 | 0.81x | 83.3% | +0.051 | 29 | 1997 |
| string_compare | plain | 24.720 | 13.210 | 1.87x | 96.0% | +0.013 | 40 | 1830 |
| dictionary_access | plain | 123.048 | 107.658 | 1.14x | 97.4% | +0.055 | 52 | 2938 |
| do_while_break | plain | 107.316 | 5.042 | 21.28x | 95.2% | +0.003 | 34 | 1124 |
| modulo | plain | 74.784 | 9.686 | 7.72x | 95.2% | +0.008 | 25 | 1250 |
| negation | plain | 111.625 | 6.770 | 16.49x | 95.3% | +0.023 | 25 | 1135 |
| float_division | plain | 127.175 | 6.732 | 18.89x | 94.7% | +0.006 | 29 | 1124 |
| int64_bitwise | plain | 186.475 | 13.722 | 13.59x | 96.0% | +0.016 | 33 | 1276 |
| convert_64 | plain | 250.172 | 24.877 | 10.06x | 97.0% | +0.073 | 31 | 1590 |
| narrow_ints | plain | 230.517 | 17.072 | 13.50x | 97.0% | +0.010 | 34 | 1536 |
| handle_parameter | plain | 86.926 | 33.271 | 2.61x | 87.7% | +0.046 | 36 | 2583 |
| handle_parameter | linecb | 105.492 | 128.357 | 0.82x | 87.7% | +0.070 | 36 | 2583 |
| increments | plain | 188.447 | 16.099 | 11.71x | 96.7% | +0.009 | 39 | 1550 |
| mixed_numeric | plain | 175.798 | 22.354 | 7.86x | 96.2% | +0.024 | 34 | 1578 |
| wide_globals | plain | 87.007 | 3.361 | 25.89x | 94.9% | +0.004 | 24 | 1031 |
| by_reference | plain | 64.532 | 3.181 | 20.29x | 93.5% | +0.013 | 31 | 1377 |
| by_reference | linecb | 84.605 | 94.421 | 0.90x | 93.5% | +0.050 | 31 | 1377 |
| handle_conversion | plain | 43.623 | 36.003 | 1.21x | 89.4% | +0.095 | 56 | 4589 |
| handle_conversion | linecb | 53.620 | 59.489 | 0.90x | 89.4% | +0.073 | 56 | 4589 |
| globals_compound | plain | 71.242 | 6.752 | 10.55x | 94.8% | +0.004 | 26 | 1046 |
| reference_return | plain | 68.891 | 44.670 | 1.54x | 91.8% | +0.042 | 19 | 911 |
| cast_heavy | plain | 1512.366 | 30.787 | 49.12x | 82.9% | +0.059 | 57 | 4884 |
| tick_spawn_vehicle | plain | 85.534 | 65.146 | 1.31x | 97.2% | +0.044 | 52 | 2567 |
| tick_spawn_vehicle | linecb | 100.797 | 112.198 | 0.90x | 97.2% | +0.053 | 52 | 2567 |
| tick_with_arithmetic | plain | 662.646 | 39.534 | 16.76x | 93.3% | +0.041 | 36 | 1559 |
| tick_with_switch | plain | 24.184 | 13.191 | 1.83x | 92.8% | +0.027 | 31 | 1516 |
| tick_with_state | plain | 26.041 | 12.226 | 2.13x | 92.0% | +0.045 | 39 | 2671 |
| many_short_ticks | plain | 26.891 | 21.314 | 1.26x | 88.4% | +0.036 | 25 | 1338 |
| many_short_ticks | fullcov | 29.498 | 31.424 | 0.94x | 94.2% | +0.045 | 26 | 1544 |
| script_object_loop | plain | 59.711 | 45.118 | 1.32x | 89.5% | +0.047 | 28 | 1901 |
| script_object_loop | linecb | 70.376 | 84.427 | 0.83x | 89.5% | +0.060 | 28 | 1901 |
| delegate_call | plain | 10.540 | 6.177 | 1.71x | 88.4% | +0.042 | 28 | 1980 |
| delegate_call | linecb | 15.184 | 18.865 | 0.80x | 88.4% | +0.046 | 28 | 1980 |
| delegate_call | fullcov | 10.369 | 8.493 | 1.22x | 94.2% | +0.038 | 30 | 2201 |
| int_divide | plain | 279.180 | 37.734 | 7.40x | 97.3% | +0.041 | 31 | 2231 |
| int_divide | intdiv | 224.285 | 25.082 | 8.94x | 96.8% | +0.021 | 31 | 1772 |
| unoptimized | plain | 21.237 | 1.518 | 13.99x | 94.8% | +0.038 | 71 | 4590 |
| unoptimized | noopt | 33.782 | 2.776 | 12.17x | 96.3% | +0.059 | 74 | 6113 |

## Summary

- **Default (`plain`) rows: 63.** Median speedup **7.40x**, range **0.81x to 49.12x**. Instruction coverage median **93.3%** (82.9% to 97.4%). Build cost median **+0.036 ms**, worst **+0.095 ms**.
- **Line-callback (`linecb`) rows: 11.** Median **0.84x**, range **0.72x to 0.92x**. Every statement is a hand-off point, so this is the per-block entry cost with little of the block left to amortise it.
- **Compute-heavy loops that never hand off** are the fast end: `cast_heavy` 49.12x (direct script-object refcount/addref fast path), `nested_loop` 29.93x, `arith_int` 29.45x, `globals` 29.02x, `int64_arith` 28.53x, `arith_double` 28.46x, `many_locals` 26.90x, `bitwise_shift` 26.14x, `expression_depth` 26.03x, `wide_globals` 25.89x, `arith_float` 25.26x, `try_catch` 24.82x.
- **Call-heavy and object-lifecycle scripts** improved with native callee continuation and direct script-object refcounting, but still sit at the low end: `native_calls` 1.87x, `generic_calls` 1.83x, `script_calls` 1.70x, `handles` 2.01x, `handle_guards` 2.89x, `script_object_loop` 1.32x, `handle_conversion` 1.21x; `try_catch_throwing` is the row below parity at 0.81x.
- **`fullcov` rows** remain the evidence for keeping both translator `Options` flags off by default: several lose relative to their `plain` twins (`array_index` 0.88x, `many_short_ticks` 0.94x) while `native_calls` (1.93x), `recursion` (1.13x) and `delegate_call` (1.22x) are exceptions; `RET`/`Thiscall1` stay refused in the shipped configuration (`no translation: RET x226  Thiscall1 x5`).
- **Coverage:** the suite translated **197 distinct opcodes** and handed over **2** (`RET`, `Thiscall1`). The residual is still dominated by `RET` on call-heavy rows; `RET`/`Thiscall1` are deliberate refusals.
- **Reading a row:** both timing columns come from the same binary, but ratios move with interpreter code layout and machine state across rebuilds and runs. The pooled two-run figures reduce scheduling noise; absolute timings are not portable. See the note below.

## Comparison with angelsea

Benchmarked against [`angelscript-tools/angelscript-jit`](https://github.com/angelscript-tools/angelscript-jit), the maintained MIR-based fork of angelsea (built against the same AngelScript 2.38.0 SDK source). Both are Release MSVC 19.51 on the same machine with the same 63 workload scripts and host bindings. Angelsea runs with `asEP_BUILD_WITHOUT_LINE_CUES` and eager compilation and its default `JitConfig`; asjit runs the menu configuration (`plain`). Both arms per JIT use the interpreter from the same build; 5 repetitions per arm, fastest reported, two warm-ups.

| Workload | asjit | angelsea | Faster |
| --- | ---: | ---: | --- |
| arith_int | 29.45x | 32.16x | angelsea |
| arith_float | 25.26x | 10.95x | asjit |
| arith_double | 28.46x | 14.25x | asjit |
| int64_arith | 28.53x | 20.30x | asjit |
| uint_arith | 7.17x | 5.95x | asjit |
| compare_branch | 18.24x | 5.29x | asjit |
| float_compare | 24.03x | 27.08x | angelsea |
| bitwise_shift | 26.14x | 19.75x | asjit |
| convert | 21.70x | 3.58x | asjit |
| nested_loop | 29.93x | 47.64x | angelsea |
| globals | 29.02x | 28.20x | asjit |
| many_locals | 26.90x | 38.81x | angelsea |
| member_access | 2.30x | 2.50x | angelsea |
| handle_guards | 2.89x | 3.97x | angelsea |
| native_calls | 1.87x | 10.92x | angelsea |
| generic_calls | 1.83x | 1.57x | asjit |
| script_calls | 1.70x | 2.77x | angelsea |
| array_methods | 1.39x | 4.40x | angelsea |
| array_index | 1.78x | 4.17x | angelsea |
| string_build | 1.52x | 9.97x | angelsea |
| handles | 2.01x | 1.76x | asjit |
| handles_nocount | 16.54x | 24.96x | angelsea |
| value_objects | 5.15x | 5.32x | angelsea |
| division | 6.40x | 17.42x | angelsea |
| pow_double | 1.92x | 1.44x | asjit |
| pow_int | 6.48x | 2.18x | asjit |
| switch_heavy | 3.05x | 5.56x | angelsea |
| bool_values | 10.64x | 22.24x | angelsea |
| short_circuit | 19.37x | 4.93x | asjit |
| expression_depth | 26.03x | 20.61x | asjit |
| recursion | 1.96x | 3.88x | angelsea |
| funcdef_callback | 1.62x | 1.98x | angelsea |
| array_literal | 1.14x | 0.77x | asjit |
| dictionary_literal | 1.06x | 1.04x | asjit |
| try_catch | 24.82x | 46.90x | angelsea |
| try_catch_throwing | 0.81x | 0.94x | mismatch |
| string_compare | 1.87x | 8.61x | angelsea |
| dictionary_access | 1.14x | 1.38x | angelsea |
| do_while_break | 21.28x | 41.70x | angelsea |
| modulo | 7.72x | 6.84x | asjit |
| negation | 16.49x | 8.29x | asjit |
| float_division | 18.89x | 18.96x | angelsea |
| int64_bitwise | 13.59x | 29.82x | angelsea |
| convert_64 | 10.06x | 1.19x | mismatch |
| narrow_ints | 13.50x | 8.67x | asjit |
| handle_parameter | 2.61x | 2.70x | angelsea |
| increments | 11.71x | 9.91x | asjit |
| mixed_numeric | 7.86x | 4.12x | asjit |
| wide_globals | 25.89x | 24.87x | asjit |
| by_reference | 20.29x | 32.16x | angelsea |
| handle_conversion | 1.21x | 1.96x | angelsea |
| globals_compound | 10.55x | 0.49x | asjit |
| reference_return | 1.54x | 4.34x | angelsea |
| cast_heavy | 49.12x | 1.03x | asjit |
| tick_spawn_vehicle | 1.31x | 8.74x | angelsea |
| tick_with_arithmetic | 16.76x | 12.23x | asjit |
| tick_with_switch | 1.83x | 5.50x | angelsea |
| tick_with_state | 2.13x | 6.46x | angelsea |
| many_short_ticks | 1.26x | 2.47x | angelsea |
| script_object_loop | 1.32x | 1.98x | angelsea |
| delegate_call | 1.71x | 1.24x | asjit |
| int_divide | 7.40x | 3.69x | mismatch |
| unoptimized | 13.99x | 13.41x | asjit |

### What the comparison shows

- **asjit is faster on 27 of the 60 comparable rows**, angelsea on 33. Median speedup is **7.45x** for asjit and **6.21x** for angelsea over their own interpreters.
- **Where asjit wins:** `cast_heavy` 47.7x relative advantage (direct script-object reference counting), `globals_compound` 21.5x (promoted global addresses and fused read-modify-write), `convert` 6.06x (promoted conversion operands), `short_circuit` 3.93x, `compare_branch` 3.45x, `pow_int` 2.97x, `arith_float` 2.31x, `arith_double` 2.00x, `negation` 1.99x, `mixed_numeric` 1.91x, and it is ahead on `int64_arith`, `bitwise_shift`, `expression_depth`, `globals`, `wide_globals`, `narrow_ints`, `increments`, `modulo`, `handles`, `dictionary_literal`, `unoptimized` and `tick_with_arithmetic`. Its callee-continuation and register-promotion paths (`script_calls` 1.70x, `handle_guards` 2.89x) close much of the VM round-trip gap.
- **Where angelsea still wins:** native/system-call-heavy rows (`native_calls`, `string_build`, `string_compare`, `array_methods`, `tick_*`), where it emits direct native calls and elides marshalling while asjit still calls `CallSystemFunction`; and some float/loop rows (`float_compare` 27.08x vs 24.03x in this run, `arith_int`, `nested_loop`, `many_locals`). Its whole-function MIR register allocation still wins on `nested_loop`/`many_locals`.
- **Three workloads diverge under angelsea:** `try_catch_throwing`, `convert_64` and `int_divide` still produce different output from the interpreter in this harness; asjit matches the interpreter on all three.
- **Compile cost:** angelsea eager compilation adds median **3.65 ms** per module (range **2.13-15.88 ms**) vs asjit median **+0.036 ms** (worst **+0.095 ms**).
- **Configuration caveat:** asjit preserves suspension/line-callback and exception semantics in its `plain` configuration; angelsea removes line cues and enables `hack_ignore_suspend`/`hack_ignore_exceptions` by default. Some of its remaining edge on statement/call-heavy rows is that difference in semantics rather than only code quality.

## Notes

The `intdiv` and `noopt` rows are deliberate engine departures: `intdiv` permits integer division so the division handlers are reachable, and `noopt` disables the bytecode optimizer so the translator sees shapes the menu's engine never emits. `linecb` installs a line callback, the watchdog configuration, where every statement becomes a hand-off point. `fullcov` turns on both `asjit::Options` flags (`translate_returns` and `translate_object_method_calls`).

The build includes value-register caching, whole-function register promotion for frame variables and conversion temporaries (volatile registers first for leaf functions, all nonvolatile GPR/XMM slots with save/restore), promoted `this` and global-address registers, RIP-relative embedded float/double constants, post-compile in-place bytecode peepholes and jump threading (public API only), compare/branch fusion (integer and floating point), constant folding of shifts, arithmetic, bitwise ops, division/modulo magic sequences and float/double immediates, LEA strength reduction, fused `this`/member-reference field accesses and global read-modify-write triples, shared exit epilogues with flush-free returns, a permanent Win64 home area, SIMD 16-byte inline copies and small inline zeroing, native callee continuation for script calls and constructors, and direct reference counting for script objects. Build times reuse per-thread translation scratch buffers, merge promotion analysis into the bytecode walk, and avoid copying compile-result arrays.

