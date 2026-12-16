//
// Created by X-ray on 13/09/2026.
//

#include "script_fuzzer.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <utility>

namespace base::asjit::fuzz {
  namespace {
    // SplitMix64: small, fast, and good enough that consecutive seeds give unrelated programs.
    class Rng {
    public:
      explicit Rng(std::uint64_t seed) : state_(seed ^ 0x9E3779B97F4A7C15ull) {}

      std::uint64_t Next() {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
      }

      std::uint32_t Range(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(Next() % bound);
      }

      bool Chance(std::uint32_t numerator, std::uint32_t denominator) {
        return Range(denominator) < numerator;
      }

      template <typename T>
      const T& Pick(const std::vector<T>& values) {
        return values[Range(static_cast<std::uint32_t>(values.size()))];
      }

    private:
      std::uint64_t state_;
    };

    struct Vars {
      std::vector<std::string> ints;
      std::vector<std::string> uints;
      std::vector<std::string> int64s;
      std::vector<std::string> uint64s;
      std::vector<std::string> floats;
      std::vector<std::string> doubles;
      std::vector<std::string> bools;
      std::vector<std::string> strings;

      // Extra side-effect-free expressions of the matching type, used as leaves.
      std::vector<std::string> int_leaves;
      std::vector<std::string> float_leaves;

      bool has_node = false;
      bool has_node_null = false;
      bool has_handle = false;
      bool has_vec = false;
      bool has_funcdef = false;
    };

    constexpr const char* kIntLiterals[] = {
        "0", "1", "2", "3", "5", "7", "-1", "-7", "13", "-123", "255", "1024", "65535", "1234567", "-987654",
        "2147483647", "-2147483647",
    };
    constexpr const char* kUIntLiterals[] = {
        "0", "1", "3", "7", "255", "65535", "0x80000000", "0xFFFFFFFF", "123456789",
    };
    constexpr const char* kInt64Literals[] = {
        "0", "1", "-1", "7", "-13", "123456789", "5000000000", "9223372036854775807", "-9223372036854775807",
    };
    constexpr const char* kUInt64Literals[] = {
        "0", "1", "7", "123456789", "18000000000", "18446744073709551615",
    };
    constexpr const char* kFloatLiterals[] = {
        "0.0f", "1.0f", "-1.0f", "0.5f", "-0.25f", "1.5f", "3.14159f", "123.5f", "-4096.0f",
    };
    constexpr const char* kDoubleLiterals[] = {
        "0.0", "1.0", "-1.0", "0.5", "-0.25", "1.5", "3.14159265358979", "123.5", "-4096.0", "1.0e15",
    };
    constexpr const char* kStringLiterals[] = {
        "\"alpha\"", "\"beta\"", "\"gamma\"", "\"delta\"", "\"\"", "\"xyz123\"",
    };
    constexpr const char* kIntConstDivisors[] = {
        "2", "3", "7", "10", "16", "255", "65537", "-3", "-7", "-16", "-1", "2147483647",
        "-2147483647 - 1",
    };
    constexpr const char* kUIntConstDivisors[] = {
        "2", "3", "7", "10", "16", "255", "65537", "2147483648", "4294967295",
    };
    constexpr const char* kInt64ConstDivisors[] = {
        "2", "3", "7", "10", "16", "255", "65537", "1099511628211", "-3", "-7", "-16",
        "-9223372036854775807 - 1",
    };
    constexpr const char* kUInt64ConstDivisors[] = {
        "2", "3", "7", "10", "16", "255", "1099511628211", "9223372036854775808",
        "18446744073709551615",
    };
    constexpr const char* kFloatDivisors[] = {"1.5f", "-0.75f", "2.0f", "0.5f", "4.0f"};
    constexpr const char* kDoubleDivisors[] = {"1.5", "-0.75", "2.0", "0.5", "4.0"};

    template <typename T, std::size_t N>
    const T& PickLiteral(Rng& rng, const T (&values)[N]) {
      return values[rng.Range(static_cast<std::uint32_t>(N))];
    }

    const char* PickCompareOp(Rng& rng) {
      static constexpr const char* kOps[] = {"==", "!=", "<", "<=", ">", ">="};
      return kOps[rng.Range(6)];
    }

    class Generator {
    public:
      explicit Generator(std::uint64_t seed) : rng_(seed) {}

      std::string Build() {
        std::ostringstream out;
        out << "class Node {\n"
               "  int v;\n"
               "  Node() { v = 0; }\n"
               "  Node(int a) { v = a; }\n"
               "  int Get() { return v; }\n"
               "  void Add(int x) { v += x; }\n"
               "};\n\n";

        if (rng_.Chance(1, 3)) {
          has_funcdef_ = true;
          Vars helper_vars;
          helper_vars.ints = {"x"};
          out << "funcdef int Op(int);\n";
          out << "int OpA(int x) { return " << IntExpr(helper_vars, 2) << "; }\n";
          out << "int OpB(int x) { return " << IntExpr(helper_vars, 2) << "; }\n\n";
        }

        EmitHelpers(out);

        out << "int g_i0 = " << LiteralInt() << ";\n";
        out << "uint g_u0 = " << LiteralUInt() << ";\n";
        out << "int64 g_l0 = " << LiteralInt64() << ";\n";
        out << "uint64 g_q0 = " << LiteralUInt64() << ";\n";
        out << "double g_d0 = " << LiteralDouble() << ";\n";
        out << "bool g_b0 = true;\n";
        out << "string g_s0 = \"global\";\n\n";

        Vars main_vars;
        main_vars.ints = {"i0", "i1", "i2", "g_i0"};
        main_vars.uints = {"u0", "u1", "g_u0"};
        main_vars.int64s = {"l0", "l1", "g_l0"};
        main_vars.uint64s = {"q0", "q1", "g_q0"};
        main_vars.floats = {"f0", "f1"};
        main_vars.doubles = {"d0", "d1", "g_d0"};
        main_vars.bools = {"b0", "b1", "g_b0"};
        main_vars.strings = {"s0", "s1", "g_s0"};
        main_vars.int_leaves = {"node0.Get()", "h0.Value()", "nval.Get()"};
        main_vars.float_leaves = {"v0.GetX()", "v1.GetX()"};
        main_vars.has_node = true;
        main_vars.has_node_null = true;
        main_vars.has_handle = true;
        main_vars.has_vec = true;
        main_vars.has_funcdef = has_funcdef_;

        out << "void main() {\n";
        out << "  int i0 = " << LiteralInt() << ";\n";
        out << "  int i1 = " << LiteralInt() << ";\n";
        out << "  int i2 = " << LiteralInt() << ";\n";
        out << "  uint u0 = " << LiteralUInt() << ";\n";
        out << "  uint u1 = " << LiteralUInt() << ";\n";
        out << "  int64 l0 = " << LiteralInt64() << ";\n";
        out << "  int64 l1 = " << LiteralInt64() << ";\n";
        out << "  uint64 q0 = " << LiteralUInt64() << ";\n";
        out << "  uint64 q1 = " << LiteralUInt64() << ";\n";
        out << "  float f0 = " << LiteralFloat() << ";\n";
        out << "  float f1 = " << LiteralFloat() << ";\n";
        out << "  double d0 = " << LiteralDouble() << ";\n";
        out << "  double d1 = " << LiteralDouble() << ";\n";
        out << "  bool b0 = true;\n";
        out << "  bool b1 = false;\n";
        out << "  string s0 = " << LiteralString() << ";\n";
        out << "  string s1 = " << LiteralString() << ";\n";
        out << "  int z0 = 0;\n";
        out << "  array<int> a0 = {" << LiteralInt() << ", " << LiteralInt() << ", " << LiteralInt() << ", "
            << LiteralInt() << ", " << LiteralInt() << "};\n";
        out << "  Node@ node0 = Node(" << LiteralInt() << ");\n";
        out << "  Node@ nodeNull = null;\n";
        out << "  Node nval = Node(" << LiteralInt() << ");\n";
        out << "  Handle@ h0 = Handle(" << (rng_.Chance(1, 2) ? 1 : 2) << ");\n";
        out << "  Vec3 v0(" << LiteralFloat() << ", " << LiteralFloat() << ", " << LiteralFloat() << ");\n";
        out << "  Vec3 v1 = v0;\n";
        if (has_funcdef_)
          out << "  Op@ op = @OpA;\n";
        out << "\n";

        const int statements = 12 + static_cast<int>(rng_.Range(10));
        for (int i = 0; i < statements; ++i)
          Statement(out, main_vars, "  ", 2, false);

        out << "\n";
        PrintState(out, main_vars);
        out << "}\n";
        return out.str();
      }

    private:
      void EmitHelpers(std::ostringstream& out) {
        {
          Vars v;
          v.ints = {"a", "b"};
          out << "int fi(int a, int b) {\n";
          out << "  int x = " << IntExpr(v, 3) << ";\n";
          v.ints.push_back("x");
          if (rng_.Chance(2, 3))
            out << "  if (" << BoolExpr(v, 2) << ") { x += " << IntExpr(v, 2) << "; } else { x ^= " << IntExpr(v, 2)
                << "; }\n";
          out << "  return " << IntExpr(v, 3) << ";\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.uints = {"a"};
          v.ints = {"b"};
          out << "uint fu(uint a, int b) {\n";
          out << "  uint x = " << UIntExpr(v, 2) << ";\n";
          v.uints.push_back("x");
          if (rng_.Chance(1, 2))
            out << "  x += " << UIntExpr(v, 2) << ";\n";
          out << "  return " << UIntExpr(v, 2) << ";\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.int64s = {"a", "b"};
          out << "int64 fl(int64 a, int64 b) {\n";
          out << "  int64 x = " << Int64Expr(v, 2) << ";\n";
          v.int64s.push_back("x");
          if (rng_.Chance(1, 2))
            out << "  x -= " << Int64Expr(v, 2) << ";\n";
          out << "  return " << Int64Expr(v, 2) << ";\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.doubles = {"a", "b"};
          v.ints = {"c"};
          out << "double fd(double a, double b, int c) {\n";
          out << "  double x = " << DoubleExpr(v, 2) << ";\n";
          v.doubles.push_back("x");
          if (rng_.Chance(1, 2))
            out << "  x = x + " << DoubleExpr(v, 2) << ";\n";
          out << "  return " << DoubleExpr(v, 2) << ";\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.ints = {"a", "b"};
          out << "bool fb(int a, int b) {\n";
          out << "  return " << BoolExpr(v, 2) << ";\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.ints = {"x", "r"};
          out << "int sw(int x) {\n";
          out << "  int r = x;\n";
          out << "  switch (x & 7) {\n";
          const int cases = 3 + static_cast<int>(rng_.Range(3));
          for (int i = 0; i < cases; ++i)
            out << "  case " << i << ": r " << (i == 0 ? "+=" : (i & 1) ? "^=" : "-=") << " " << IntExpr(v, 2)
                << "; break;\n";
          out << "  default: r += " << IntExpr(v, 2) << "; break;\n";
          out << "  }\n";
          out << "  return r;\n";
          out << "}\n\n";
        }
        {
          Vars v;
          v.ints = {"depth", "acc"};
          out << "int rec(int depth, int acc) {\n";
          out << "  if (depth <= 0) { return acc; }\n";
          out << "  int next = " << IntExpr(v, 2) << ";\n";
          v.ints.push_back("next");
          if (rng_.Chance(1, 2))
            out << "  return acc + rec(depth - 1, next);\n";
          else
            out << "  return rec(depth - 1, next) - acc;\n";
          out << "}\n\n";
        }
      }

      // -----------------------------------------------------------------------
      // Leaves
      // -----------------------------------------------------------------------

      std::string LiteralInt() { return PickLiteral(rng_, kIntLiterals); }
      std::string LiteralUInt() { return PickLiteral(rng_, kUIntLiterals); }
      std::string LiteralInt64() { return PickLiteral(rng_, kInt64Literals); }
      std::string LiteralUInt64() { return PickLiteral(rng_, kUInt64Literals); }
      std::string LiteralFloat() { return PickLiteral(rng_, kFloatLiterals); }
      std::string LiteralDouble() { return PickLiteral(rng_, kDoubleLiterals); }
      std::string LiteralString() { return PickLiteral(rng_, kStringLiterals); }

      std::string IntLeaf(const Vars& v) {
        std::vector<std::string> leaves;
        for (const auto& name : v.ints)
          leaves.push_back(name);
        for (const auto& expr : v.int_leaves)
          leaves.push_back(expr);
        leaves.push_back(LiteralInt());
        return rng_.Pick(leaves);
      }

      std::string UIntLeaf(const Vars& v) {
        if (!v.uints.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.uints);
        return LiteralUInt();
      }

      std::string Int64Leaf(const Vars& v) {
        if (!v.int64s.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.int64s);
        return LiteralInt64();
      }

      std::string UInt64Leaf(const Vars& v) {
        if (!v.uint64s.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.uint64s);
        return LiteralUInt64();
      }

      std::string FloatLeaf(const Vars& v) {
        std::vector<std::string> leaves;
        for (const auto& name : v.floats)
          leaves.push_back(name);
        for (const auto& expr : v.float_leaves)
          leaves.push_back(expr);
        leaves.push_back(LiteralFloat());
        return rng_.Pick(leaves);
      }

      std::string DoubleLeaf(const Vars& v) {
        if (!v.doubles.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.doubles);
        return LiteralDouble();
      }

      std::string BoolLeaf(const Vars& v) {
        if (!v.bools.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.bools);
        return rng_.Chance(1, 2) ? "true" : "false";
      }

      std::string StringLeaf(const Vars& v) {
        if (!v.strings.empty() && rng_.Chance(1, 2))
          return rng_.Pick(v.strings);
        return LiteralString();
      }

      // -----------------------------------------------------------------------
      // Expressions
      // -----------------------------------------------------------------------

      std::string IntExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return IntLeaf(v);

        switch (rng_.Range(17)) {
        case 0:
          return "(-(" + IntExpr(v, depth - 1) + "))";
        case 1:
          return "(~" + IntExpr(v, depth - 1) + ")";
        case 2:
          return "(" + IntExpr(v, depth - 1) + " + " + IntExpr(v, depth - 1) + ")";
        case 3:
          return "(" + IntExpr(v, depth - 1) + " - " + IntExpr(v, depth - 1) + ")";
        case 4:
          return "(" + IntExpr(v, depth - 1) + " * " + IntExpr(v, depth - 1) + ")";
        case 5:
          return "((" + IntExpr(v, depth - 1) + ") / (((" + IntExpr(v, depth - 1) + ") & 3) + 1))";
        case 6:
          return "((" + IntExpr(v, depth - 1) + ") % (((" + IntExpr(v, depth - 1) + ") & 7) + 1))";
        case 7:
          return "(" + IntExpr(v, depth - 1) + " & " + IntExpr(v, depth - 1) + ")";
        case 8:
          return "(" + IntExpr(v, depth - 1) + " | " + IntExpr(v, depth - 1) + ")";
        case 9:
          return "(" + IntExpr(v, depth - 1) + " ^ " + IntExpr(v, depth - 1) + ")";
        case 10:
          return "(" + IntExpr(v, depth - 1) + " << ((" + IntExpr(v, depth - 1) + ") & 31))";
        case 11:
          return "(" + IntExpr(v, depth - 1) + " >> ((" + IntExpr(v, depth - 1) + ") & 31))";
        case 12:
          return "((" + BoolExpr(v, depth - 1) + ") ? (" + IntExpr(v, depth - 1) + ") : (" + IntExpr(v, depth - 1) +
                 "))";
        case 13: {
          switch (rng_.Range(2)) {
          case 0:
            return "int(" + UIntLeaf(v) + ")";
          default:
            return "int(" + Int64Leaf(v) + ")";
          }
        }
        case 14:
          return "((" + IntExpr(v, depth - 1) + ") / int(" + PickLiteral(rng_, kIntConstDivisors) + "))";
        case 15:
          return "((" + IntExpr(v, depth - 1) + ") % int(" + PickLiteral(rng_, kIntConstDivisors) + "))";
        default:
          // The four-step division guard above can still hit a zero divisor, so this arm keeps the
          // non-faulting operators well represented.
          return "(" + IntExpr(v, depth - 1) + " + " + IntExpr(v, depth - 1) + ")";
        }
      }

      std::string UIntExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return UIntLeaf(v);

        switch (rng_.Range(12)) {
        case 0:
          return "(" + UIntExpr(v, depth - 1) + " + " + UIntExpr(v, depth - 1) + ")";
        case 1:
          return "(" + UIntExpr(v, depth - 1) + " - " + UIntExpr(v, depth - 1) + ")";
        case 2:
          return "(" + UIntExpr(v, depth - 1) + " * " + UIntExpr(v, depth - 1) + ")";
        case 3:
          return "((" + UIntExpr(v, depth - 1) + ") / (((" + UIntExpr(v, depth - 1) + ") & 7) + 1))";
        case 4:
          return "((" + UIntExpr(v, depth - 1) + ") % (((" + UIntExpr(v, depth - 1) + ") & 7) + 1))";
        case 5:
          return "(" + UIntExpr(v, depth - 1) + " & " + UIntExpr(v, depth - 1) + ")";
        case 6:
          return "(" + UIntExpr(v, depth - 1) + " | " + UIntExpr(v, depth - 1) + ")";
        case 7:
          return "(" + UIntExpr(v, depth - 1) + " ^ " + UIntExpr(v, depth - 1) + ")";
        case 8:
          return "(" + UIntExpr(v, depth - 1) + " << ((" + UIntExpr(v, depth - 1) + ") & 31))";
        case 9:
          return "((" + UIntExpr(v, depth - 1) + ") / uint(" + PickLiteral(rng_, kUIntConstDivisors) + "))";
        case 10:
          return "((" + UIntExpr(v, depth - 1) + ") % uint(" + PickLiteral(rng_, kUIntConstDivisors) + "))";
        default:
          return "(" + UIntExpr(v, depth - 1) + " >> ((" + UIntExpr(v, depth - 1) + ") & 31))";
        }
      }

      std::string Int64Expr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return Int64Leaf(v);

        switch (rng_.Range(15)) {
        case 0:
          return "(-(" + Int64Expr(v, depth - 1) + "))";
        case 1:
          return "(~" + Int64Expr(v, depth - 1) + ")";
        case 2:
          return "(" + Int64Expr(v, depth - 1) + " + " + Int64Expr(v, depth - 1) + ")";
        case 3:
          return "(" + Int64Expr(v, depth - 1) + " - " + Int64Expr(v, depth - 1) + ")";
        case 4:
          return "(" + Int64Expr(v, depth - 1) + " * " + Int64Expr(v, depth - 1) + ")";
        case 5:
          return "((" + Int64Expr(v, depth - 1) + ") / (((" + Int64Expr(v, depth - 1) + ") & 3) + 1))";
        case 6:
          return "((" + Int64Expr(v, depth - 1) + ") % (((" + Int64Expr(v, depth - 1) + ") & 7) + 1))";
        case 7:
          return "(" + Int64Expr(v, depth - 1) + " & " + Int64Expr(v, depth - 1) + ")";
        case 8:
          return "(" + Int64Expr(v, depth - 1) + " | " + Int64Expr(v, depth - 1) + ")";
        case 9:
          return "(" + Int64Expr(v, depth - 1) + " ^ " + Int64Expr(v, depth - 1) + ")";
        case 10:
          return "(" + Int64Expr(v, depth - 1) + " << ((" + Int64Expr(v, depth - 1) + ") & 63))";
        case 11:
          return "(" + Int64Expr(v, depth - 1) + " >> ((" + Int64Expr(v, depth - 1) + ") & 63))";
        case 12:
          return "((" + Int64Expr(v, depth - 1) + ") / int64(" + PickLiteral(rng_, kInt64ConstDivisors) + "))";
        case 13:
          return "((" + Int64Expr(v, depth - 1) + ") % int64(" + PickLiteral(rng_, kInt64ConstDivisors) + "))";
        default:
          return "((" + BoolExpr(v, depth - 1) + ") ? (" + Int64Expr(v, depth - 1) + ") : (" + Int64Expr(v, depth - 1) +
                 "))";
        }
      }

      std::string UInt64Expr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return UInt64Leaf(v);
        switch (rng_.Range(9)) {
        case 0:
          return "(" + UInt64Expr(v, depth - 1) + " + " + UInt64Expr(v, depth - 1) + ")";
        case 1:
          return "(" + UInt64Expr(v, depth - 1) + " * " + UInt64Expr(v, depth - 1) + ")";
        case 2:
          return "((" + UInt64Expr(v, depth - 1) + ") / (((" + UInt64Expr(v, depth - 1) + ") & 7) + 1))";
        case 3:
          return "(" + UInt64Expr(v, depth - 1) + " & " + UInt64Expr(v, depth - 1) + ")";
        case 4:
          return "(" + UInt64Expr(v, depth - 1) + " | " + UInt64Expr(v, depth - 1) + ")";
        case 5:
          return "(" + UInt64Expr(v, depth - 1) + " << ((" + UInt64Expr(v, depth - 1) + ") & 63))";
        case 6:
          return "((" + UInt64Expr(v, depth - 1) + ") / uint64(" + PickLiteral(rng_, kUInt64ConstDivisors) + "))";
        case 7:
          return "((" + UInt64Expr(v, depth - 1) + ") % uint64(" + PickLiteral(rng_, kUInt64ConstDivisors) + "))";
        default:
          return "(" + UInt64Expr(v, depth - 1) + " >> ((" + UInt64Expr(v, depth - 1) + ") & 63))";
        }
      }

      std::string FloatExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return FloatLeaf(v);
        switch (rng_.Range(8)) {
        case 0:
          return "(-(" + FloatExpr(v, depth - 1) + "))";
        case 1:
          return "(" + FloatExpr(v, depth - 1) + " + " + FloatExpr(v, depth - 1) + ")";
        case 2:
          return "(" + FloatExpr(v, depth - 1) + " - " + FloatExpr(v, depth - 1) + ")";
        case 3:
          return "(" + FloatExpr(v, depth - 1) + " * " + FloatExpr(v, depth - 1) + ")";
        case 4:
          return "(" + FloatExpr(v, depth - 1) + " / " + PickLiteral(rng_, kFloatDivisors) + ")";
        case 5:
          return "float(" + IntLeaf(v) + ")";
        case 6:
          return "float(" + DoubleLeaf(v) + ")";
        default:
          return "((" + BoolExpr(v, depth - 1) + ") ? (" + FloatExpr(v, depth - 1) + ") : (" + FloatExpr(v, depth - 1) +
                 "))";
        }
      }

      std::string DoubleExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(3, 10))
          return DoubleLeaf(v);
        switch (rng_.Range(9)) {
        case 0:
          return "(-(" + DoubleExpr(v, depth - 1) + "))";
        case 1:
          return "(" + DoubleExpr(v, depth - 1) + " + " + DoubleExpr(v, depth - 1) + ")";
        case 2:
          return "(" + DoubleExpr(v, depth - 1) + " - " + DoubleExpr(v, depth - 1) + ")";
        case 3:
          return "(" + DoubleExpr(v, depth - 1) + " * " + DoubleExpr(v, depth - 1) + ")";
        case 4:
          return "(" + DoubleExpr(v, depth - 1) + " / " + PickLiteral(rng_, kDoubleDivisors) + ")";
        case 5:
          return "double(" + IntLeaf(v) + ")";
        case 6:
          return "double(" + FloatLeaf(v) + ")";
        case 7:
          return "double(" + Int64Leaf(v) + ")";
        default:
          return "((" + BoolExpr(v, depth - 1) + ") ? (" + DoubleExpr(v, depth - 1) + ") : (" + DoubleExpr(v, depth - 1) +
                 "))";
        }
      }

      std::string BoolExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(2, 10))
          return BoolLeaf(v);
        switch (rng_.Range(10)) {
        case 0:
        case 1:
          return "(" + IntExpr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + IntExpr(v, depth - 1) + ")";
        case 2:
          return "(" + UIntExpr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + UIntExpr(v, depth - 1) + ")";
        case 3:
          return "(" + Int64Expr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + Int64Expr(v, depth - 1) + ")";
        case 4:
          return "(" + UInt64Expr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + UInt64Expr(v, depth - 1) + ")";
        case 5:
          return "(" + DoubleExpr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + DoubleExpr(v, depth - 1) + ")";
        case 6:
          return "(" + FloatExpr(v, depth - 1) + " " + PickCompareOp(rng_) + " " + FloatExpr(v, depth - 1) + ")";
        case 7:
          return "!(" + BoolExpr(v, depth - 1) + ")";
        case 8:
          return "(" + BoolExpr(v, depth - 1) + " " + (rng_.Chance(1, 2) ? "&&" : "||") + " " + BoolExpr(v, depth - 1) +
                 ")";
        default:
          if (v.has_node && rng_.Chance(1, 2))
            return "(node0 is null)";
          if (v.has_node_null)
            return "(nodeNull is null)";
          return "(" + StringLeaf(v) + " " + (rng_.Chance(1, 2) ? "==" : "!=") + " " + StringLeaf(v) + ")";
        }
      }

      std::string StringExpr(const Vars& v, int depth) {
        if (depth <= 0 || rng_.Chance(1, 2))
          return StringLeaf(v);
        return "(" + StringLeaf(v) + " + " + StringLeaf(v) + ")";
      }

      // -----------------------------------------------------------------------
      // Statements
      // -----------------------------------------------------------------------

      void ShowExpr(std::ostringstream& out, const Vars& v, const std::string& ind) {
        switch (rng_.Range(9)) {
        case 0:
          out << ind << "show(" << IntExpr(v, 2) << ");\n";
          break;
        case 1:
          out << ind << "show(" << UIntExpr(v, 2) << ");\n";
          break;
        case 2:
          out << ind << "show(" << Int64Expr(v, 2) << ");\n";
          break;
        case 3:
          out << ind << "show(" << UInt64Expr(v, 2) << ");\n";
          break;
        case 4:
          out << ind << "show(" << FloatExpr(v, 2) << ");\n";
          break;
        case 5:
          out << ind << "show(" << DoubleExpr(v, 2) << ");\n";
          break;
        case 6:
          out << ind << "show(" << BoolExpr(v, 2) << ");\n";
          break;
        case 7:
          out << ind << "show(" << StringExpr(v, 1) << ");\n";
          break;
        default:
          out << ind << "show(" << IntExpr(v, 1) << ");\n";
          break;
        }
      }

      void SimpleStatement(std::ostringstream& out, const Vars& v, const std::string& ind, bool in_loop,
                           bool calls_allowed) {
        const int choice = static_cast<int>(rng_.Range(calls_allowed ? 26 : 22));
        switch (choice) {
        case 0:
          out << ind << rng_.Pick(v.ints) << " = " << IntExpr(v, 2) << ";\n";
          break;
        case 1: {
          static constexpr const char* kCompound[] = {"+=", "-=", "*=", "^=", "&=", "|="};
          out << ind << rng_.Pick(v.ints) << " " << kCompound[rng_.Range(6)] << " " << IntExpr(v, 2) << ";\n";
          break;
        }
        case 2:
          out << ind << rng_.Pick(v.ints) << (rng_.Chance(1, 2) ? "++" : "--") << ";\n";
          break;
        case 3:
          out << ind << rng_.Pick(v.uints) << " = " << UIntExpr(v, 2) << ";\n";
          break;
        case 4:
          out << ind << rng_.Pick(v.uints) << " |= " << UIntExpr(v, 2) << ";\n";
          break;
        case 5:
          out << ind << rng_.Pick(v.int64s) << " = " << Int64Expr(v, 2) << ";\n";
          break;
        case 6:
          out << ind << rng_.Pick(v.int64s) << " += " << Int64Expr(v, 2) << ";\n";
          break;
        case 7:
          out << ind << rng_.Pick(v.uint64s) << " = " << UInt64Expr(v, 2) << ";\n";
          break;
        case 8:
          out << ind << rng_.Pick(v.floats) << " " << (rng_.Chance(1, 2) ? "+=" : "-=") << " " << FloatExpr(v, 2)
              << ";\n";
          break;
        case 9:
          out << ind << rng_.Pick(v.doubles) << " " << (rng_.Chance(1, 2) ? "+=" : "*=") << " " << DoubleExpr(v, 2)
              << ";\n";
          break;
        case 10:
          out << ind << rng_.Pick(v.bools) << " = " << BoolExpr(v, 2) << ";\n";
          break;
        case 11:
          out << ind << rng_.Pick(v.strings) << " = " << StringLeaf(v) << ";\n";
          break;
        case 12:
          out << ind << rng_.Pick(v.strings) << " = " << StringExpr(v, 1) << ";\n";
          break;
        case 13:
          out << ind << "a0[(" << IntExpr(v, 1) << ") & 3] = " << IntExpr(v, 2) << ";\n";
          break;
        case 14:
          out << ind << rng_.Pick(v.ints) << " = a0[(" << IntExpr(v, 1) << ") & 3];\n";
          break;
        case 15:
          if (!in_loop) {
            out << ind << "a0.insertLast(" << IntExpr(v, 1) << ");\n";
          } else {
            out << ind << rng_.Pick(v.ints) << " = a0[(" << IntExpr(v, 1) << ") & 3];\n";
          }
          break;
        case 16:
          ShowExpr(out, v, ind);
          break;
        case 17:
          if (v.has_node) {
            switch (rng_.Range(4)) {
            case 0:
              out << ind << "node0.v = " << IntExpr(v, 2) << ";\n";
              break;
            case 1:
              out << ind << "node0.Add(" << IntExpr(v, 2) << ");\n";
              break;
            case 2:
              out << ind << "nval.Add(" << IntExpr(v, 2) << ");\n";
              break;
            default:
              out << ind << "@node0 = Node(" << IntExpr(v, 1) << ");\n";
              break;
            }
          } else {
            SendCounterAssignment(out, v, ind);
          }
          break;
        case 18:
          if (v.has_handle)
            out << ind << "@h0 = Handle(" << (rng_.Chance(1, 2) ? 1 : 2) << ");\n";
          else
            ShowExpr(out, v, ind);
          break;
        case 19:
          if (v.has_vec) {
            switch (rng_.Range(3)) {
            case 0:
              out << ind << "v0.x = " << FloatExpr(v, 2) << ";\n";
              break;
            case 1:
              out << ind << "v1 = v0;\n";
              break;
            default:
              out << ind << "v0 = Vec3(" << LiteralFloat() << ", " << LiteralFloat() << ", " << LiteralFloat()
                  << ");\n";
              break;
            }
          } else {
            ShowExpr(out, v, ind);
          }
          break;
        case 20:
          // A guarded fault, so both fault routes and exception unwinding are driven.
          if (rng_.Chance(1, 3) && v.has_node_null) {
            out << ind << "try { nodeNull.v = " << IntExpr(v, 1) << "; } catch { " << rng_.Pick(v.ints) << " += 9; }\n";
          } else if (rng_.Chance(1, 2)) {
            out << ind << "try { " << rng_.Pick(v.ints) << " = " << IntExpr(v, 1) << " / z0; } catch { "
                << rng_.Pick(v.ints) << " += 3; }\n";
          } else {
            out << ind << "try { " << rng_.Pick(v.ints) << " = a0[99]; } catch { " << rng_.Pick(v.ints)
                << " += 7; }\n";
          }
          break;
        case 21:
          out << ind << rng_.Pick(v.ints) << " = sw(" << IntExpr(v, 1) << ");\n";
          break;
        case 22:
          out << ind << rng_.Pick(v.ints) << " = fi(" << IntExpr(v, 1) << ", " << IntExpr(v, 1) << ");\n";
          break;
        case 23:
          out << ind << rng_.Pick(v.uints) << " = fu(" << UIntExpr(v, 1) << ", " << IntExpr(v, 1) << ");\n";
          break;
        case 24:
          out << ind << rng_.Pick(v.int64s) << " = fl(" << Int64Expr(v, 1) << ", " << Int64Expr(v, 1) << ");\n";
          break;
        case 25:
          switch (rng_.Range(4)) {
          case 0:
            out << ind << rng_.Pick(v.doubles) << " = fd(" << DoubleExpr(v, 1) << ", " << DoubleExpr(v, 1) << ", "
                << IntExpr(v, 1) << ");\n";
            break;
          case 1:
            out << ind << rng_.Pick(v.bools) << " = fb(" << IntExpr(v, 1) << ", " << IntExpr(v, 1) << ");\n";
            break;
          case 2:
            out << ind << rng_.Pick(v.ints) << " = rec(" << (rng_.Range(5)) << ", " << IntExpr(v, 1) << ");\n";
            break;
          default:
            if (v.has_funcdef) {
              out << ind << "if (" << BoolExpr(v, 1) << ") { @op = @OpA; } else { @op = @OpB; }\n";
              out << ind << rng_.Pick(v.ints) << " += op(" << IntExpr(v, 1) << ");\n";
            } else {
              out << ind << rng_.Pick(v.ints) << " = rec(" << (rng_.Range(4)) << ", " << IntExpr(v, 1) << ");\n";
            }
            break;
          }
          break;
        default:
          ShowExpr(out, v, ind);
          break;
        }
      }

      void SendCounterAssignment(std::ostringstream& out, const Vars& v, const std::string& ind) {
        out << ind << rng_.Pick(v.ints) << " = " << IntExpr(v, 2) << ";\n";
      }

      void Statement(std::ostringstream& out, const Vars& v, const std::string& ind, int depth, bool in_loop) {
        if (depth <= 0 || in_loop || rng_.Chance(3, 4)) {
          SimpleStatement(out, v, ind, in_loop, true);
          return;
        }

        switch (rng_.Range(5)) {
        case 0: {
          out << ind << "if (" << BoolExpr(v, 2) << ") {\n";
          SimpleStatement(out, v, ind + "  ", false, true);
          if (rng_.Chance(1, 2))
            SimpleStatement(out, v, ind + "  ", false, true);
          out << ind << "} else {\n";
          SimpleStatement(out, v, ind + "  ", false, true);
          out << ind << "}\n";
          break;
        }
        case 1: {
          const int id = loop_id_++;
          const int count = 1 + static_cast<int>(rng_.Range(6));
          out << ind << "for (int lf" << id << " = 0; lf" << id << " < " << count << "; lf" << id << "++) {\n";
          const Vars& inner = v;
          SimpleStatement(out, inner, ind + "  ", true, true);
          if (rng_.Chance(1, 2))
            SimpleStatement(out, inner, ind + "  ", true, true);
          out << ind << "}\n";
          break;
        }
        case 2: {
          const int id = loop_id_++;
          const int count = 1 + static_cast<int>(rng_.Range(5));
          out << ind << "int lw" << id << " = " << count << ";\n";
          out << ind << "while (lw" << id << " > 0) {\n";
          out << ind << "  lw" << id << "--;\n";
          const Vars& inner = v;
          SimpleStatement(out, inner, ind + "  ", true, true);
          if (rng_.Chance(1, 3)) {
            out << ind << "  if (" << BoolExpr(inner, 1) << ") { break; }\n";
          }
          out << ind << "}\n";
          break;
        }
        case 3: {
          const int id = loop_id_++;
          const int count = 1 + static_cast<int>(rng_.Range(5));
          out << ind << "int ld" << id << " = " << count << ";\n";
          out << ind << "do {\n";
          const Vars& inner = v;
          SimpleStatement(out, inner, ind + "  ", true, true);
          out << ind << "  ld" << id << "--;\n";
          out << ind << "} while (ld" << id << " > 0);\n";
          break;
        }
        default: {
          out << ind << "switch ((" << IntExpr(v, 1) << ") & 7) {\n";
          const int cases = 1 + static_cast<int>(rng_.Range(4));
          bool used[8] = {};
          for (int i = 0; i < cases; ++i) {
            int c = static_cast<int>(rng_.Range(8));
            while (used[c])
              c = (c + 1) & 7;
            used[c] = true;
            out << ind << "case " << c << ":\n";
            SimpleStatement(out, v, ind + "  ", false, true);
            if (rng_.Chance(2, 3))
              out << ind << "  break;\n";
          }
          out << ind << "default:\n";
          SimpleStatement(out, v, ind + "  ", false, true);
          out << ind << "  break;\n";
          out << ind << "}\n";
          break;
        }
        }
      }

      void PrintState(std::ostringstream& out, const Vars& v) {
        for (const auto& name : v.ints)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.uints)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.int64s)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.uint64s)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.floats)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.doubles)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.bools)
          out << "  show(" << name << ");\n";
        for (const auto& name : v.strings)
          out << "  show(" << name << ");\n";
        out << "  show(int(a0.length()));\n";
        out << "  show(a0[0]);\n";
        out << "  show(a0[1]);\n";
        out << "  show(node0.Get());\n";
        out << "  show(nodeNull is null);\n";
        out << "  show(nval.Get());\n";
        out << "  show(h0.Value());\n";
        out << "  show(v0.x);\n";
        out << "  show(v0.y);\n";
        out << "  show(v0.z);\n";
        out << "  show(v1.x);\n";
        if (v.has_funcdef)
          out << "  show(op(" << v.ints.front() << "));\n";
      }

      Rng rng_;
      int loop_id_ = 0;
      bool has_funcdef_ = false;
    };

    std::string DescribeOutcome(const std::string& label, const support::RunOutcome& outcome) {
      std::ostringstream out;
      out << "  " << label << ": built=" << (outcome.built ? "yes" : "no")
          << " result=" << outcome.execution_result
          << " exception=\"" << outcome.exception_string << "\" line_callbacks=" << outcome.line_callbacks
          << " functions_compiled=" << outcome.functions_compiled << "\n";
      if (!outcome.built && !outcome.errors.empty())
        out << "  " << label << " build errors:\n" << outcome.errors << "\n";
      std::string output = outcome.output;
      if (output.size() > 2000)
        output = output.substr(0, 2000) + "\n... (truncated)\n";
      out << "  " << label << " output:\n" << output << "\n";
      return out.str();
    }
  } // namespace

  const char* ConfigName(Config config) {
    switch (config) {
    case Config::Plain:
      return "plain";
    case Config::LineCallback:
      return "linecb";
    case Config::NoOptimizer:
      return "noopt";
    case Config::FullCoverage:
      return "fullcov";
    }
    return "?";
  }

  support::EngineConfig EngineConfigFor(Config config) {
    support::EngineConfig result;
    switch (config) {
    case Config::Plain:
      break;
    case Config::LineCallback:
      result.line_callback = true;
      break;
    case Config::NoOptimizer:
      result.optimize_bytecode = false;
      break;
    case Config::FullCoverage:
      result.translate_returns = true;
      result.translate_object_method_calls = true;
      break;
    }
    return result;
  }

  std::string GenerateProgram(std::uint64_t seed) {
    return Generator(seed).Build();
  }

  std::string CheckProgram(const std::string& program, const support::EngineConfig& config, FuzzSummary* summary) {
    support::EngineConfig interpreted_config = config;
    interpreted_config.use_jit = false;
    support::EngineConfig compiled_config = config;
    compiled_config.use_jit = true;

    const auto interpreted = support::RunScriptWithConfig(program, interpreted_config);
    const auto compiled = support::RunScriptWithConfig(program, compiled_config);

    if (!interpreted.built)
      return "the generated script did not build interpreted:\n" + interpreted.errors;
    if (!compiled.built)
      return "the generated script did not build compiled:\n" + compiled.errors;
    if (!interpreted.entry_found || !compiled.entry_found)
      return "main() was not found in the built module";
    if (compiled.functions_compiled == 0 || !compiled.entry_has_jit)
      return "the JIT did not compile the generated program (functions_compiled=" +
             std::to_string(compiled.functions_compiled) + ", entry_has_jit=" +
             (compiled.entry_has_jit ? "true" : "false") + ")";

    if (interpreted.execution_result != compiled.execution_result)
      return "execution results differ:\n" + DescribeOutcome("interpreted", interpreted) +
             DescribeOutcome("compiled", compiled);
    if (interpreted.output != compiled.output)
      return "script output differs:\n" + DescribeOutcome("interpreted", interpreted) +
             DescribeOutcome("compiled", compiled);
    if (interpreted.exception_string != compiled.exception_string)
      return "exception strings differ:\n" + DescribeOutcome("interpreted", interpreted) +
             DescribeOutcome("compiled", compiled);

    if (config.line_callback) {
      if (interpreted.line_callbacks == 0)
        return "the line callback never fired in the interpreted arm";
      if (interpreted.line_callbacks != compiled.line_callbacks)
        return "line callback counts differ (interpreted " + std::to_string(interpreted.line_callbacks) + ", compiled " +
               std::to_string(compiled.line_callbacks) + "):\n" + DescribeOutcome("interpreted", interpreted) +
               DescribeOutcome("compiled", compiled);
    }

    if (summary != nullptr) {
      for (std::size_t i = 0; i < summary->opcodes_translated.size(); ++i) {
        summary->opcodes_translated[i] += compiled.opcodes_translated[i];
        summary->opcodes_walked[i] += compiled.opcodes_walked[i];
      }
      summary->instructions_translated += compiled.instructions_translated;
      summary->instructions_total += compiled.instructions_total;
    }
    return {};
  }

  FuzzSummary RunFuzz(const FuzzOptions& options, const std::function<void(const FailureReport&)>& on_failure) {
    FuzzSummary summary;
    const Config rotate[] = {Config::LineCallback, Config::NoOptimizer, Config::FullCoverage};

    for (std::uint64_t i = 0; i < options.iterations; ++i) {
      const auto seed = options.start_seed + i;
      const auto program = GenerateProgram(seed);
      ++summary.iterations;

      std::vector<Config> configs = options.configs;
      if (configs.empty()) {
        if (options.every_config) {
          configs = {Config::Plain, Config::LineCallback, Config::NoOptimizer, Config::FullCoverage};
        } else {
          configs = {Config::Plain, rotate[(seed >> 8) % 3]};
        }
      }

      for (const auto config : configs) {
        ++summary.checks;
        const auto message = CheckProgram(program, EngineConfigFor(config), &summary);
        if (!message.empty()) {
          summary.failed = true;
          summary.failure.seed = seed;
          summary.failure.config = ConfigName(config);
          summary.failure.program = program;
          summary.failure.message = message;
          if (on_failure)
            on_failure(summary.failure);
          if (!options.continue_on_failure)
            return summary;
        }
      }
    }
    return summary;
  }

} // namespace base::asjit::fuzz
