//
// Created by X-ray on 13/09/2026.
//

#include "native_workloads.hpp"

#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace base::asjit::bench {
  void NativeStubTouch(int value);

  namespace {

    std::int64_t g_counter = 0;
    std::int64_t g_accumulator = 0;
    std::int32_t g_compound_count = 1;
    float g_compound_scale = 1.0f;
    std::int8_t g_tiny = 3;
    std::uint8_t g_byte = 7;
    std::int16_t g_short = 11;
    std::uint16_t g_word = 13;
    std::int32_t g_int = 1;
    std::int64_t g_wide = 2;
    double g_double = 3.0;
    std::uint64_t g_uwide = 4;

    std::uint64_t NativeArithInt(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++)
        total += i * 3 - (i >> 2) + 7;
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeArithFloat(int iterations) {
      float total = 0.0f;
      for (int i = 0; i < iterations; i++) {
        float f = static_cast<float>(i);
        total += f * 1.5f - f * 0.25f;
      }
      return std::bit_cast<std::uint32_t>(total);
    }

    std::uint64_t NativeArithDouble(int iterations) {
      double total = 0.0;
      for (int i = 0; i < iterations; i++) {
        double d = static_cast<double>(i);
        total += d * 1.5 - d * 0.25;
      }
      return std::bit_cast<std::uint64_t>(total);
    }

    std::uint64_t NativeInt64Arith(int iterations) {
      std::int64_t acc = 123456789;
      for (int i = 0; i < iterations; i++) {
        const std::int64_t v = i;
        acc = acc * 3 - (acc >> 7) + v;
        acc = acc ^ (v << 9);
      }
      return static_cast<std::uint64_t>(acc);
    }

    std::uint64_t NativeUintArith(int iterations) {
      std::uint32_t acc = 33554432;
      for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(iterations); i++) {
        acc = acc * 1103515245u + 12345u;
        if (acc > 2147483648u)
          acc = acc ^ (acc >> 3);
      }
      return acc;
    }

    std::uint64_t NativeCompareBranch(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        if (i < iterations / 2)
          total += i;
        else
          total -= i;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeFloatCompare(int iterations) {
      int hits = 0;
      float a = 1.0f;
      float b = 2.0f;
      for (int i = 0; i < iterations; i++) {
        const float f = static_cast<float>(i) * 0.5f;
        if (f < a)
          hits += 1;
        else if (f > b)
          hits -= 1;
        a = a + 0.5f;
        b = b + 0.25f;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(hits));
    }

    std::uint64_t NativeBitwiseShift(int iterations) {
      std::uint32_t acc = 0x9E3779B9u;
      for (int i = 0; i < iterations; i++) {
        const std::uint32_t v = static_cast<std::uint32_t>(i);
        acc = (acc ^ (v << 3)) & 0xFFFFFFFFu;
        acc = (acc | (v >> 2)) ^ (~v);
        acc = (acc + v) & 0x7FFFFFFFu;
      }
      return acc;
    }

    std::uint64_t NativeConvert(int iterations) {
      int acc = 0;
      for (int i = 0; i < iterations; i++) {
        const float f = static_cast<float>(i);
        const double d = static_cast<double>(f);
        const int back = static_cast<int>(d);
        const std::int8_t sb = static_cast<std::int8_t>(back);
        const std::uint16_t uw = static_cast<std::uint16_t>(back);
        const std::uint32_t u = static_cast<std::uint32_t>(static_cast<int>(sb)) + static_cast<std::uint32_t>(uw);
        acc += static_cast<int>(u);
        acc += static_cast<int>(static_cast<float>(back));
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(acc));
    }

    std::uint64_t NativeNestedLoop(int outer) {
      int total = 0;
      for (int i = 0; i < outer; i++) {
        for (int j = 0; j < 8; j++)
          total += i * j;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeGlobals(int iterations) {
      g_counter = 0;
      g_accumulator = 0;
      for (int i = 0; i < iterations; i++) {
        g_counter = g_counter + i;
        g_accumulator = g_accumulator - 1;
      }
      return static_cast<std::uint64_t>(g_counter + g_accumulator);
    }

    std::uint64_t NativeManyLocals(int iterations) {
      int a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, total = 0;
      for (int i = 0; i < iterations; i++) {
        a = a + i; b = b ^ a; c = c + b; d = d - c;
        e = e + d; f = f ^ e; g = g + f; h = h - g;
        total = total + h;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeNativeCalls(int iterations) {
      for (int i = 0; i < iterations; i++)
        NativeStubTouch(i);
      return 0;
    }

    int NativeLeaf(int v) { return v * 3 + 1; }
    int NativeMiddle(int v) { return NativeLeaf(v) - 2; }

    std::uint64_t NativeScriptCalls(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++)
        total += NativeMiddle(i);
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeArrayMethods(int iterations) {
      std::vector<int> values;
      values.reserve(16);
      for (int i = 0; i < iterations; i++) {
        values.insert(values.end(), i);
        if (values.size() > 16)
          values.erase(values.begin());
      }
      return static_cast<std::uint64_t>(values.size());
    }

    std::uint64_t NativeArrayIndex(int iterations) {
      std::vector<int> values;
      values.reserve(64);
      for (int i = 0; i < 64; i++)
        values.push_back(i);
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        const int index = i & 63;
        values[static_cast<std::size_t>(index)] = values[static_cast<std::size_t>(index)] + 1;
        total += values[static_cast<std::size_t>(index)];
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeStringCompare(int iterations) {
      const std::string candidate = "adder";
      const std::string other = "adder";
      const std::string third = "banshee";
      int hits = 0;
      for (int i = 0; i < iterations; i++) {
        if (candidate == other) hits += 1;
        if (third != candidate) hits += 2;
        if (candidate < third) hits += 3;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(hits));
    }

    int NativeClassify(int value) {
      switch (value % 4) {
      case 0: return 10;
      case 1: return 20;
      case 2: return 30;
      default: return 40;
      }
    }

    std::uint64_t NativeSwitchHeavy(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++)
        total += NativeClassify(i);
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeShortCircuit(int iterations) {
      int hits = 0;
      for (int i = 0; i < iterations; i++) {
        const bool a = (i & 1) == 0;
        const bool b = (i & 2) == 0;
        const bool c = (i & 4) == 0;
        if (a && b && c) hits += 1;
        if (a || b || c) hits += 2;
        if (!a && (b || !c)) hits += 3;
        if (!(a || (b && c))) hits -= 1;
        if (!a) hits -= 2;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(hits));
    }

    std::uint64_t NativeExpressionDepth(int iterations) {
      int acc = 1;
      for (int i = 0; i < iterations; i++) {
        acc = ((((i * 3 + 11) * 5 - 7) * 9 + 13) ^ ((i << 3) + (i >> 2)))
              + ((acc * 7 - 5) >> 1);
        acc = acc + (((i & 3) == 0) ? 1 : (acc & 1));
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(acc));
    }

    int NativeDescend(int depth, int seed) {
      if (depth <= 0)
        return seed;
      return seed + NativeDescend(depth - 1, (seed * 3 + depth) & 1023);
    }

    std::uint64_t NativeRecursion(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++)
        total += NativeDescend(6, i & 31);
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeDoWhileBreak(int iterations) {
      int total = 0;
      int i = 0;
      do {
        i++;
        if ((i & 3) == 0)
          continue;
        total += i & 7;
      } while (i < iterations);

      int j = 0;
      while (true) {
        j++;
        if (j >= iterations)
          break;
        total += j & 3;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeModulo(int iterations) {
      int total = 0;
      const int a = 1000003;
      const std::uint32_t b = 4294967291u;
      const std::int64_t c = 1234567891011;
      const std::uint64_t d = 1099511628211ull;
      for (int i = 1; i < iterations; i++) {
        const int v = i & 1023;
        total += a % (v + 1);
        total += static_cast<int>(b % (static_cast<std::uint32_t>(v) + 1));
        total += static_cast<int>(c % (static_cast<std::int64_t>(v) + 1));
        total += static_cast<int>(d % (static_cast<std::uint64_t>(v) + 1));
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeNegation(int iterations) {
      int total = 0;
      int i32 = 7;
      float f32 = 1.5f;
      double f64 = 2.5;
      std::int64_t i64 = 123456789;
      for (int i = 0; i < iterations; i++) {
        total += -i32 + static_cast<int>(-f32) + static_cast<int>(-f64) + static_cast<int>(-i64);
        i32 = i32 + 1;
        f32 = f32 + 0.5f;
        f64 = f64 + 0.25;
        i64 = i64 + 1;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeFloatDivision(int iterations) {
      float total = 1.0f;
      int hits = 0;
      for (int i = 1; i < iterations; i++) {
        const float f = static_cast<float>(i) * 0.5f;
        total = total + 1000.0f / f;
        if (f < i)
          hits += 1;
        if ((i & 1023) == 0)
          total = 1.0f;
      }
      return std::bit_cast<std::uint32_t>(total + static_cast<float>(hits));
    }

    std::uint64_t NativeInt64Bitwise(int iterations) {
      std::int64_t acc = 0x0123456789ABCDEF;
      const std::int64_t mask = 0x00FF00FF00FF00FF;
      for (int i = 0; i < iterations; i++) {
        const std::int64_t v = i;
        acc = (acc & mask) | (v & ~mask);
        acc = acc ^ (~v);
        acc = acc >> 5;
        acc = acc + (v >> 3);
        acc--;
        if (acc == v)
          acc = acc + 1;
        if (acc < 0)
          acc = -acc;
      }
      return static_cast<std::uint64_t>(acc);
    }

    std::uint64_t NativeNarrowInts(int iterations) {
      std::int8_t tiny = 1;
      std::uint8_t byte = 2;
      std::int16_t shortish = 3;
      std::uint16_t word = 4;
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        tiny++; byte++; shortish++; word++;
        tiny--; byte--; shortish--; word--;
        total += static_cast<int>(tiny) + static_cast<int>(byte) + static_cast<int>(shortish) + static_cast<int>(word);
        g_tiny = tiny; g_byte = byte; g_short = shortish; g_word = word;
        total += static_cast<int>(g_tiny) + static_cast<int>(g_byte) + static_cast<int>(g_short) + static_cast<int>(g_word);
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeIncrements(int iterations) {
      int total = 0;
      int i = 0;
      std::int64_t wide = 1000;
      float f = 1.0f;
      double d = 1.0;
      for (int n = 0; n < iterations; n++) {
        total += i++;
        total += --i;
        wide++;
        wide--;
        f++;
        d--;
        f--;
        d++;
        total += static_cast<int>(f) + static_cast<int>(d) + static_cast<int>(wide);
      }
      for (int n = iterations; n > 0; n--)
        total += n & 1;
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::uint64_t NativeWideGlobals(int iterations) {
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        g_int = 1234567;
        g_wide = 1234567890123;
        g_double = 0.5;
        g_uwide = 98765432109876;
        total += g_int;
        total += static_cast<int>(g_wide);
        total += static_cast<int>(g_double);
        total += static_cast<int>(g_uwide);
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    std::int64_t NativeAccumulate(const std::int64_t& seed, int iterations) {
      std::int64_t acc = seed;
      for (int i = 0; i < iterations; i++)
        acc = acc + seed;
      return acc;
    }

    void NativeBump(std::int64_t& total, int iterations) {
      for (int i = 0; i < iterations; i++)
        total = total + 1;
    }

    std::uint64_t NativeByReference(int iterations) {
      std::int64_t total = 0;
      NativeBump(total, iterations);
      return static_cast<std::uint64_t>(total + NativeAccumulate(1234567890123, iterations));
    }

    std::uint64_t NativeGlobalsCompound(int iterations) {
      g_compound_count = 1;
      g_compound_scale = 1.0f;
      for (int i = 0; i < iterations; i++) {
        g_compound_count += 3;
        g_compound_count *= 2;
        g_compound_count -= 1;
        g_compound_scale *= 1.5f;
        g_compound_scale += 0.25f;
        if (g_compound_count > 1000000) {
          g_compound_count = 1;
          g_compound_scale = 1.0f;
        }
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(g_compound_count + static_cast<int>(g_compound_scale)));
    }

    std::uint64_t NativeBoolValues(int iterations) {
      int value1 = 0;
      int value2 = 0;
      int* first = &value1;
      int* second = &value2;
      int hits = 0;
      for (int i = 0; i < iterations; i++) {
        const int a = i;
        const int b = iterations - i;
        const bool lt = a < b;
        const bool le = a <= b;
        const bool gt = a > b;
        const bool ge = a >= b;
        const bool eq = a == b;
        const bool ne = a != b;
        const bool same = first == second;
        const bool other = first != second;
        hits += (lt ? 1 : 0) + (le ? 2 : 0) + (eq ? 3 : 0);
        hits -= (gt ? 1 : 0) + (ge ? 2 : 0) + (ne ? 4 : 0);
        hits += (same ? 5 : 0) + (other ? 6 : 0);
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(hits));
    }

    struct NativeNode {
      int value = 0;
      int Bump() {
        value = value + 1;
        return value;
      }
    };

    std::uint64_t NativeHandleGuards(int iterations) {
      NativeNode node;
      NativeNode* held = &node;
      NativeNode* alias = held;
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        total += alias->Bump();
        total += held->value;
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    struct NativeBody {
      int value = 1;
      int weight = 3;
      int Bump() {
        value = value * 3 + weight;
        weight = weight + 1;
        return value;
      }
      int Get() const { return value + weight; }
    };

    std::uint64_t NativeMemberAccess(int iterations) {
      NativeBody b;
      int total = 0;
      for (int i = 0; i < iterations; i++) {
        total += b.Bump();
        total = total ^ b.Get();
      }
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

    struct NativeParticle {
      int id;
      float life;
      NativeParticle(int seed) : id(seed), life(static_cast<float>(seed & 15) * 0.25f) {}
      float Step(float dt) {
        life -= dt;
        return life;
      }
    };

    std::uint64_t NativeScriptObjectLoop(int iterations) {
      float total = 0.0f;
      for (int i = 0; i < iterations; i++) {
        NativeParticle p(i);
        total += p.Step(0.5f) + static_cast<float>(p.id & 3);
      }
      return std::bit_cast<std::uint32_t>(total);
    }

    struct NativeScale {
      int factor;
      int Apply(int v) const { return v * factor; }
      int Add(int v) const { return v + factor; }
    };

    std::uint64_t NativeDelegateCall(int iterations) {
      const NativeScale scale{3};
      int (NativeScale::*apply)(int) const = &NativeScale::Apply;
      int total = 0;
      for (int i = 0; i < iterations; i++)
        total += (scale.*apply)(i & 63);
      return static_cast<std::uint64_t>(static_cast<std::uint32_t>(total));
    }

  } // namespace

  const std::vector<NativeWorkload>& NativeWorkloads() {
    static const std::vector<NativeWorkload> workloads = {
        {"arith_int", 30000000, NativeArithInt},
        {"arith_float", 20000000, NativeArithFloat},
        {"arith_double", 15000000, NativeArithDouble},
        {"int64_arith", 8000000, NativeInt64Arith},
        {"uint_arith", 8000000, NativeUintArith},
        {"compare_branch", 20000000, NativeCompareBranch},
        {"float_compare", 12000000, NativeFloatCompare},
        {"bitwise_shift", 20000000, NativeBitwiseShift},
        {"convert", 10000000, NativeConvert},
        {"nested_loop", 3000000, NativeNestedLoop},
        {"globals", 20000000, NativeGlobals},
        {"many_locals", 6000000, NativeManyLocals},
        {"native_calls", 2000000, NativeNativeCalls},
        {"script_calls", 2000000, NativeScriptCalls},
        {"array_methods", 200000, NativeArrayMethods},
        {"array_index", 2000000, NativeArrayIndex},
        {"string_compare", 300000, NativeStringCompare},
        {"switch_heavy", 3000000, NativeSwitchHeavy},
        {"short_circuit", 4000000, NativeShortCircuit},
        {"expression_depth", 6000000, NativeExpressionDepth},
        {"recursion", 400000, NativeRecursion},
        {"do_while_break", 3000000, NativeDoWhileBreak},
        {"modulo", 2000000, NativeModulo},
        {"negation", 3000000, NativeNegation},
        {"float_division", 4000000, NativeFloatDivision},
        {"int64_bitwise", 4000000, NativeInt64Bitwise},
        {"narrow_ints", 3000000, NativeNarrowInts},
        {"increments", 3000000, NativeIncrements},
        {"wide_globals", 2000000, NativeWideGlobals},
        {"by_reference", 2000000, NativeByReference},
        {"globals_compound", 2000000, NativeGlobalsCompound},
        {"bool_values", 4000000, NativeBoolValues},
        {"handle_guards", 5000000, NativeHandleGuards},
        {"member_access", 6000000, NativeMemberAccess},
        {"script_object_loop", 600000, NativeScriptObjectLoop},
        {"delegate_call", 400000, NativeDelegateCall},
    };
    return workloads;
  }

} // namespace base::asjit::bench
