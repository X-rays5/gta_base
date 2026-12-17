//
// Created by X-ray on 13/09/2026.
//

#include "emitter.hpp"

#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// The interpreter's own integer exponent routines.
//
// These four are declared rather than reimplemented, and that is the whole point of the calls below.
// An integer power is not `pow` narrowed to an integer: it has its own overflow rule, and the rule is
// not the one the arithmetic suggests. `as_powi(2097153, 3)` reports overflow although the product
// fits in the 64 bits it is computed in, because the rule tests the *base* against a precomputed bound
// per exponent rather than testing the product. That bound table (`pow_info`) lives in as_context.cpp
// and is not published, so a translation that guessed it would raise where the interpreter returns a
// value - the one failure mode a JIT cannot have.
//
// Declaring them is what avoids the guess. They are free functions with external linkage in the same
// namespace as the public API, defined in as_context.cpp and compiled into the same `angelscript`
// static library this target already links, so the call resolves at link time. The dependency is on a
// symbol rather than on a header or a class layout: nothing here includes an internal header, and no
// private member is named. The declaration has to match the definition exactly - if a future
// AngelScript changes one of these signatures the link fails loudly, which is the behaviour to want
// from a declaration that cannot be checked against a published header.
//
// This has to sit at global scope, reopening the real namespace, rather than inside the anonymous
// namespace below: a nested `namespace AngelScript` there would declare a *new* namespace that shadows
// the SDK's for the rest of the translation unit, and every `asBC_*` in the switch would stop naming
// the engine's.
namespace AngelScript {
  int as_powi(int base, int exponent, bool& isOverflow);
  asDWORD as_powu(asDWORD base, asDWORD exponent, bool& isOverflow);
  asINT64 as_powi64(asINT64 base, asINT64 exponent, bool& isOverflow);
  asQWORD as_powu64(asQWORD base, asQWORD exponent, bool& isOverflow);
} // namespace AngelScript

namespace base::asjit {
  namespace {
    // The scratch registers the translations below use. None of them is one the prologue keeps state
    // of its own in, so a translation is free to clobber them - and none of them can be live across an
    // instruction boundary, because every translation loads what it needs and stores what it produced.
    //
    // The plan is not "the volatile set", because rdi and rsi are non-volatile here: they carry the
    // string instructions' operands on this platform and the prologue parks them for that reason, so
    // the two are named alongside the volatile ones rather than assumed to come free with them.
    constexpr auto kScratch64 = asmjit::x86::rax;
    constexpr auto kScratch32 = asmjit::x86::eax;
    constexpr auto kScratch2_64 = asmjit::x86::rcx;
    constexpr auto kScratch2_32 = asmjit::x86::ecx;

    // An absolute address as an immediate operand, for the instructions that reach a global or a
    // constant pool entry directly. There is no relocation to apply: the addresses come from the
    // bytecode, which lives for as long as the compiled code it describes.
    [[nodiscard]] asmjit::Imm AddressImm(std::uintptr_t address) noexcept {
      return asmjit::Imm(static_cast<std::uint64_t>(address));
    }

    // Whether the object type an instruction names is one the interpreter never reference-counts.
    //
    // This is the condition that decides which half of the reference-copy handlers runs, and it is
    // read here from the same data the interpreter reads it from: the object type pointer the compiler
    // baked into the instruction. See the reference-copy cases for why that pointer can be treated as
    // an `asITypeInfo*` without an internal header and without assuming a layout.
    //
    // A null pointer answers "no", which is a hand-back rather than a translation. It cannot occur -
    // the interpreter would fault on it too, at `&objType->beh` - but the interpreter would fault
    // while running a script, where this would fault while compiling one, and taking the engine down
    // during a module build is a worse outcome than leaving the instruction to the interpreter.
    [[nodiscard]] bool IsRefcountFreeObjectType(AngelScript::asPWORD raw) noexcept {
      if (raw == 0)
        return false;
      const auto* type = reinterpret_cast<const AngelScript::asITypeInfo*>(raw);
      return (type->GetFlags() & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) != 0;
    }

    // Unsigned 64-bit to float or double, which x86 cannot do in one instruction - `cvtsi2ss` and
    // `cvtsi2sd` are both signed, and there is no unsigned form of either.
    //
    // The obvious branchless answer - halve the value, convert it, double the result - is wrong for
    // most of the range, and wrong in a way that only shows up at the rounding boundary. Halving
    // discards the low bit, so a value sitting exactly halfway between two representable results is
    // resolved by the halving rather than by the conversion: 2^53 + 1 comes out as 2^53 + 2, where
    // round-to-nearest-even says 2^53. Halving is only safe once the result's ulp is large enough
    // that the discarded bit cannot matter, which is true only above 2^63.
    //
    // So the two ranges are handled separately. Below 2^63 the top bit is clear, the value is a
    // non-negative signed 64-bit, and the signed conversion is directly correct. At or above it, the
    // halve-convert-double form is exact - and there the `| (v & 1)` sticky bit does the job it is
    // meant to, keeping the discarded low bit from turning a round-up into a round-down.
    void EmitUnsignedInt64ToFloatingPoint(asmjit::x86::Assembler& a, bool is_double) {
      asmjit::Label halve = a.new_label();
      asmjit::Label done = a.new_label();

      a.test(asmjit::x86::rax, asmjit::x86::rax);
      a.js(halve);

      if (is_double)
        a.cvtsi2sd(asmjit::x86::xmm0, asmjit::x86::rax);
      else
        a.cvtsi2ss(asmjit::x86::xmm0, asmjit::x86::rax);
      a.jmp(done);

      a.bind(halve);
      a.mov(asmjit::x86::rcx, asmjit::x86::rax);
      a.shr(asmjit::x86::rcx, 1);
      a.and_(asmjit::x86::eax, 1);
      a.or_(asmjit::x86::rcx, asmjit::x86::rax);

      if (is_double) {
        a.cvtsi2sd(asmjit::x86::xmm0, asmjit::x86::rcx);
        a.addsd(asmjit::x86::xmm0, asmjit::x86::xmm0);
      } else {
        a.cvtsi2ss(asmjit::x86::xmm0, asmjit::x86::rcx);
        a.addss(asmjit::x86::xmm0, asmjit::x86::xmm0);
      }

      a.bind(done);
    }

    // The low 32 bits of a float, as the integer whose bits they are. Used where a float constant has
    // to go through a general-purpose register to reach an SSE one - `movd` is the only way in, and
    // taking the bits apart by hand is the only way to get them into a form it accepts.
    [[nodiscard]] constexpr std::uint32_t FloatBits(float value) noexcept {
      return std::bit_cast<std::uint32_t>(value);
    }

    [[nodiscard]] unsigned VexBinaryId(unsigned legacy_id) noexcept {
      switch (legacy_id) {
      case asmjit::x86::Inst::kIdAddss:
        return asmjit::x86::Inst::kIdVaddss;
      case asmjit::x86::Inst::kIdSubss:
        return asmjit::x86::Inst::kIdVsubss;
      case asmjit::x86::Inst::kIdMulss:
        return asmjit::x86::Inst::kIdVmulss;
      case asmjit::x86::Inst::kIdDivss:
        return asmjit::x86::Inst::kIdVdivss;
      case asmjit::x86::Inst::kIdAddsd:
        return asmjit::x86::Inst::kIdVaddsd;
      case asmjit::x86::Inst::kIdSubsd:
        return asmjit::x86::Inst::kIdVsubsd;
      case asmjit::x86::Inst::kIdMulsd:
        return asmjit::x86::Inst::kIdVmulsd;
      case asmjit::x86::Inst::kIdDivsd:
        return asmjit::x86::Inst::kIdVdivsd;
      default:
        return legacy_id;
      }
    }
  } // namespace

  std::int32_t Emitter::VarDisp(std::int32_t var) noexcept {
    return -var * static_cast<std::int32_t>(sizeof(AngelScript::asDWORD));
  }

  asmjit::x86::Mem Emitter::Var64(std::int32_t var) const noexcept {
    return asmjit::x86::qword_ptr(abi_.fp, VarDisp(var));
  }

  asmjit::x86::Mem Emitter::Var32(std::int32_t var) const noexcept {
    return asmjit::x86::dword_ptr(abi_.fp, VarDisp(var));
  }

  asmjit::x86::Mem Emitter::Var16(std::int32_t var) const noexcept {
    return asmjit::x86::word_ptr(abi_.fp, VarDisp(var));
  }

  asmjit::x86::Mem Emitter::Var8(std::int32_t var) const noexcept {
    return asmjit::x86::byte_ptr(abi_.fp, VarDisp(var));
  }

  asmjit::x86::Gp Emitter::ValueRegister32() const noexcept {
    return abi_.value.r32();
  }

  asmjit::x86::Gp Emitter::ValueRegister64() const noexcept {
    return abi_.value;
  }

  const PromotedVar* Emitter::Promoted(std::int32_t var) const noexcept {
    for (std::size_t i = 0; i < abi_.promoted_count; ++i) {
      if (abi_.promoted[i].var == var)
        return &abi_.promoted[i];
    }
    return nullptr;
  }

  const ConstantAddress* Emitter::AddressSlot(std::uintptr_t address) const noexcept {
    for (std::size_t i = 0; i < abi_.address_count; ++i) {
      if (abi_.addresses[i].address == address)
        return &abi_.addresses[i];
    }
    return nullptr;
  }

  bool Emitter::IsPromoted(std::int32_t var) const noexcept {
    return Promoted(var) != nullptr;
  }

  asmjit::Operand Emitter::VarOp32(std::int32_t var) const noexcept {
    if (const auto* promoted = Promoted(var))
      return asmjit::Operand(promoted->reg.r32());
    return asmjit::Operand(asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)));
  }

  asmjit::Operand Emitter::VarOp64(std::int32_t var) const noexcept {
    if (const auto* promoted = Promoted(var))
      return asmjit::Operand(promoted->reg);
    return asmjit::Operand(asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::EmitBinary32(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                             bool commutative) {
    if (lhs == rhs) {
      if (inst_id == asmjit::x86::Inst::kIdSub || inst_id == asmjit::x86::Inst::kIdXor) {
        StoreVarImm32(dst, 0);
        return;
      }
      if (inst_id == asmjit::x86::Inst::kIdAnd || inst_id == asmjit::x86::Inst::kIdOr) {
        if (dst != lhs) {
          if (IsXmmPromoted(dst) || IsXmmPromoted(lhs)) {
            LoadVarBits32(lhs, kScratch64);
            StoreVarBits32(dst, kScratch64);
          } else if (IsPromoted(dst) || IsPromoted(lhs)) {
            a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(lhs));
          } else {
            a_.mov(kScratch32, Var32(lhs));
            a_.mov(Var32(dst), kScratch32);
          }
        }
        return;
      }
    }
    const auto* dst_promoted = Promoted(dst);
    const bool dst_is_reg = dst_promoted != nullptr && !dst_promoted->is_xmm;
    if (dst_is_reg && dst == lhs) {
      a_.emit(inst_id, VarOp32(dst), VarOp32(rhs));
      return;
    }
    if (dst_is_reg && commutative && dst == rhs) {
      a_.emit(inst_id, VarOp32(dst), VarOp32(lhs));
      return;
    }
    if (dst_is_reg && inst_id == asmjit::x86::Inst::kIdAdd) {
      const auto* lhs_promoted = Promoted(lhs);
      const auto* rhs_promoted = Promoted(rhs);
      if (lhs_promoted != nullptr && !lhs_promoted->is_xmm && rhs_promoted != nullptr &&
          !rhs_promoted->is_xmm) {
        a_.lea(dst_promoted->reg.r32(), asmjit::x86::ptr(lhs_promoted->reg, rhs_promoted->reg));
        return;
      }
    }
    if (dst_is_reg && dst != rhs) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(lhs));
      a_.emit(inst_id, VarOp32(dst), VarOp32(rhs));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
    a_.emit(inst_id, kScratch32, VarOp32(rhs));
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::EmitBinary64(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                             bool commutative) {
    if (lhs == rhs) {
      if (inst_id == asmjit::x86::Inst::kIdSub || inst_id == asmjit::x86::Inst::kIdXor) {
        StoreVarImm64(dst, 0);
        return;
      }
      if (inst_id == asmjit::x86::Inst::kIdAnd || inst_id == asmjit::x86::Inst::kIdOr) {
        if (dst != lhs) {
          if (IsXmmPromoted(dst) || IsXmmPromoted(lhs)) {
            LoadVarBits64(lhs, kScratch64);
            StoreVarBits64(dst, kScratch64);
          } else if (IsPromoted(dst) || IsPromoted(lhs)) {
            a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(lhs));
          } else {
            a_.mov(kScratch64, Var64(lhs));
            a_.mov(Var64(dst), kScratch64);
          }
        }
        return;
      }
    }
    const auto* dst_promoted = Promoted(dst);
    const bool dst_is_reg = dst_promoted != nullptr && !dst_promoted->is_xmm;
    if (dst_is_reg && dst == lhs) {
      a_.emit(inst_id, VarOp64(dst), VarOp64(rhs));
      return;
    }
    if (dst_is_reg && commutative && dst == rhs) {
      a_.emit(inst_id, VarOp64(dst), VarOp64(lhs));
      return;
    }
    if (dst_is_reg && inst_id == asmjit::x86::Inst::kIdAdd) {
      const auto* lhs_promoted = Promoted(lhs);
      const auto* rhs_promoted = Promoted(rhs);
      if (lhs_promoted != nullptr && !lhs_promoted->is_xmm && rhs_promoted != nullptr &&
          !rhs_promoted->is_xmm) {
        a_.lea(dst_promoted->reg, asmjit::x86::ptr(lhs_promoted->reg, rhs_promoted->reg));
        return;
      }
    }
    if (dst_is_reg && dst != rhs) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(lhs));
      a_.emit(inst_id, VarOp64(dst), VarOp64(rhs));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
    a_.emit(inst_id, kScratch64, VarOp64(rhs));
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
  }

  void Emitter::EmitShift32(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t count) {
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(count));
    if (IsPromoted(dst)) {
      if (dst != lhs)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(lhs));
      a_.emit(inst_id, VarOp32(dst), asmjit::x86::cl);
      return;
    }
    if (dst == lhs) {
      a_.emit(inst_id, VarOp32(dst), asmjit::x86::cl);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
    a_.emit(inst_id, kScratch32, asmjit::x86::cl);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::EmitShift64(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t count) {
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(count));
    if (IsPromoted(dst)) {
      if (dst != lhs)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(lhs));
      a_.emit(inst_id, VarOp64(dst), asmjit::x86::cl);
      return;
    }
    if (dst == lhs) {
      a_.emit(inst_id, VarOp64(dst), asmjit::x86::cl);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
    a_.emit(inst_id, kScratch64, asmjit::x86::cl);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
  }

  void Emitter::EmitShiftImmediate32(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t count) {
    const auto imm = asmjit::Imm(count & 31);
    if (IsPromoted(dst)) {
      if (dst != lhs)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(lhs));
      a_.emit(inst_id, VarOp32(dst), imm);
      return;
    }
    if (dst == lhs) {
      a_.emit(inst_id, VarOp32(dst), imm);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
    a_.emit(inst_id, kScratch32, imm);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::EmitShiftImmediate64(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t count) {
    const auto imm = asmjit::Imm(count & 63);
    if (IsPromoted(dst)) {
      if (dst != lhs)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(lhs));
      a_.emit(inst_id, VarOp64(dst), imm);
      return;
    }
    if (dst == lhs) {
      a_.emit(inst_id, VarOp64(dst), imm);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
    a_.emit(inst_id, kScratch64, imm);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
  }

  void Emitter::EmitImmediateOp32(unsigned inst_id, std::int32_t dst, std::int32_t src, std::int32_t imm) {
    if (const auto* dst_promoted = Promoted(dst); dst_promoted != nullptr && !dst_promoted->is_xmm) {
      if (dst != src) {
        const auto* src_promoted = Promoted(src);
        if (src_promoted != nullptr && !src_promoted->is_xmm &&
            (inst_id == asmjit::x86::Inst::kIdAdd ||
             (inst_id == asmjit::x86::Inst::kIdSub && imm != std::numeric_limits<std::int32_t>::min()))) {
          const auto disp = inst_id == asmjit::x86::Inst::kIdAdd ? imm : -imm;
          a_.lea(dst_promoted->reg.r32(), asmjit::x86::ptr(src_promoted->reg, disp));
          return;
        }
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
      }
      a_.emit(inst_id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    if (dst == src) {
      a_.emit(inst_id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(src));
    a_.emit(inst_id, kScratch32, asmjit::Imm(imm));
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::EmitMultiplyImmediate32(std::int32_t dst, std::int32_t src, std::int32_t imm) {
    if (imm == 0) {
      StoreVarImm32(dst, 0);
      return;
    }
    if (imm == 1) {
      if (dst != src) {
        if (IsXmmPromoted(dst) || IsXmmPromoted(src)) {
          LoadVarBits32(src, kScratch64);
          StoreVarBits32(dst, kScratch64);
        } else if (IsPromoted(dst) || IsPromoted(src)) {
          a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
        } else {
          a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(src));
          a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
        }
      }
      return;
    }
    if (imm == -1) {
      if (IsPromoted(dst) && dst == src) {
        a_.emit(asmjit::x86::Inst::kIdNeg, VarOp32(dst));
        return;
      }
    }
    if (imm == 3 || imm == 5 || imm == 9) {
      const auto* dst_promoted = Promoted(dst);
      const auto* src_promoted = Promoted(src);
      if (dst_promoted != nullptr && !dst_promoted->is_xmm && src_promoted != nullptr &&
          !src_promoted->is_xmm) {
        const unsigned shift = imm == 3 ? 1u : (imm == 5 ? 2u : 3u);
        a_.lea(dst_promoted->reg.r32(), asmjit::x86::ptr(src_promoted->reg, src_promoted->reg, shift));
        return;
      }
    }
    if (imm > 0 && (imm & (imm - 1)) == 0) {
      int shift = 0;
      for (std::uint32_t v = static_cast<std::uint32_t>(imm); v > 1; v >>= 1)
        ++shift;
      EmitShiftImmediate32(asmjit::x86::Inst::kIdShl, dst, src, shift);
      return;
    }
    if (IsPromoted(dst)) {
      a_.emit(asmjit::x86::Inst::kIdImul, VarOp32(dst), VarOp32(src), asmjit::Imm(imm));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdImul, kScratch32, VarOp32(src), asmjit::Imm(imm));
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }


  void Emitter::LoadFloatBits32(std::int32_t var, const asmjit::x86::Vec& dst) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst, promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovd, dst, promoted->reg.r32());
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovss, dst, asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::StoreFloatBits32(std::int32_t var, const asmjit::x86::Vec& src) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, promoted->vec, src);
      else
        a_.emit(asmjit::x86::Inst::kIdMovd, promoted->reg.r32(), src);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)), src);
  }

  void Emitter::LoadFloatBits64(std::int32_t var, const asmjit::x86::Vec& dst) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst, promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovq, dst, promoted->reg);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovsd, dst, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::StoreFloatBits64(std::int32_t var, const asmjit::x86::Vec& src) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, promoted->vec, src);
      else
        a_.emit(asmjit::x86::Inst::kIdMovq, promoted->reg, src);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)), src);
  }

  void Emitter::FoldBitwise32(unsigned inst_id, std::int32_t dst, std::int32_t src, std::uint32_t imm) {
    if (inst_id == asmjit::x86::Inst::kIdAnd) {
      if (imm == 0) {
        a_.mov(kScratch32, asmjit::Imm(0));
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
        return;
      }
      if (imm == 0xFFFFFFFFu) {
        FoldCopyVar32(dst, src);
        return;
      }
    } else if (inst_id == asmjit::x86::Inst::kIdOr) {
      if (imm == 0) {
        FoldCopyVar32(dst, src);
        return;
      }
      if (imm == 0xFFFFFFFFu) {
        a_.mov(kScratch32, asmjit::Imm(-1));
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
        return;
      }
    } else if (inst_id == asmjit::x86::Inst::kIdXor) {
      if (imm == 0) {
        FoldCopyVar32(dst, src);
        return;
      }
      if (imm == 0xFFFFFFFFu) {
        if (const auto* dst_promoted = Promoted(dst); dst_promoted != nullptr && !dst_promoted->is_xmm) {
          if (dst != src)
            a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
          a_.emit(asmjit::x86::Inst::kIdNot, VarOp32(dst));
          return;
        }
        if (dst == src) {
          a_.emit(asmjit::x86::Inst::kIdNot, VarOp32(dst));
          return;
        }
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(src));
        a_.emit(asmjit::x86::Inst::kIdNot, kScratch32);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
        return;
      }
    }
    if (const auto* dst_promoted = Promoted(dst); dst_promoted != nullptr && !dst_promoted->is_xmm) {
      if (dst != src)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
      a_.emit(inst_id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    if (dst == src) {
      a_.emit(inst_id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(src));
    a_.emit(inst_id, kScratch32, asmjit::Imm(imm));
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::FoldBitwise64(unsigned inst_id, std::int32_t dst, std::int32_t src, std::uint64_t imm) {
    if (inst_id == asmjit::x86::Inst::kIdAnd) {
      if (imm == 0) {
        a_.mov(kScratch64, asmjit::Imm(0));
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
        return;
      }
      if (imm == ~std::uint64_t{0}) {
        FoldCopyVar64(dst, src);
        return;
      }
    } else if (inst_id == asmjit::x86::Inst::kIdOr) {
      if (imm == 0) {
        FoldCopyVar64(dst, src);
        return;
      }
      if (imm == ~std::uint64_t{0}) {
        a_.mov(kScratch64, asmjit::Imm(static_cast<std::int64_t>(-1)));
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
        return;
      }
    } else if (inst_id == asmjit::x86::Inst::kIdXor) {
      if (imm == 0) {
        FoldCopyVar64(dst, src);
        return;
      }
      if (imm == ~std::uint64_t{0}) {
        if (const auto* dst_promoted = Promoted(dst); dst_promoted != nullptr && !dst_promoted->is_xmm) {
          if (dst != src)
            a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(src));
          a_.emit(asmjit::x86::Inst::kIdNot, VarOp64(dst));
          return;
        }
        if (dst == src) {
          a_.emit(asmjit::x86::Inst::kIdNot, VarOp64(dst));
          return;
        }
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(src));
        a_.emit(asmjit::x86::Inst::kIdNot, kScratch64);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
        return;
      }
    }
    const auto signed_imm = static_cast<std::int64_t>(imm);
    const bool fits_imm32 = signed_imm >= std::numeric_limits<std::int32_t>::min() &&
                            signed_imm <= std::numeric_limits<std::int32_t>::max();
    const auto* dst_promoted = Promoted(dst);
    const bool dst_is_reg = dst_promoted != nullptr && !dst_promoted->is_xmm;
    const auto emit_op = [&](asmjit::Operand target) {
      if (fits_imm32) {
        a_.emit(inst_id, target, asmjit::Imm(signed_imm));
      } else {
        a_.mov(kScratch2_64, asmjit::Imm(imm));
        a_.emit(inst_id, target, kScratch2_64);
      }
    };
    if (dst_is_reg) {
      if (dst != src)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(src));
      emit_op(VarOp64(dst));
      return;
    }
    if (dst == src) {
      emit_op(VarOp64(dst));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(src));
    emit_op(kScratch64);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
  }


  void Emitter::FoldFloatBinary32(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                                  std::uint32_t bits, bool constant_is_rhs, bool commutative) {
    const auto constant = abi_.constants->Intern(a_, bits, 4);
    const std::int32_t source = constant_is_rhs ? lhs : rhs;
    const auto* dst_promoted = Promoted(dst);
    const bool dst_xmm = dst_promoted != nullptr && dst_promoted->is_xmm;
    const auto load_source = [&](const asmjit::x86::Vec& target) {
      if (IsXmmPromoted(source))
        a_.emit(asmjit::x86::Inst::kIdMovaps, target, VarOpF32(source));
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, target, VarOpF32(source));
    };
    if (abi_.avx && dst_xmm) {
      const unsigned vex = VexBinaryId(inst_id);
      if (constant_is_rhs || commutative) {
        const auto* source_promoted = Promoted(source);
        if (source_promoted != nullptr && source_promoted->is_xmm) {
          a_.emit(vex, dst_promoted->vec, source_promoted->vec, constant);
          return;
        }
        load_source(dst_promoted->vec);
        a_.emit(vex, dst_promoted->vec, dst_promoted->vec, constant);
        return;
      }
      a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, constant);
      const auto* rhs_promoted = Promoted(rhs);
      if (rhs_promoted != nullptr && rhs_promoted->is_xmm)
        a_.emit(vex, dst_promoted->vec, asmjit::x86::xmm0, rhs_promoted->vec);
      else
        a_.emit(vex, dst_promoted->vec, asmjit::x86::xmm0, VarOpF32(rhs));
      return;
    }
    if ((constant_is_rhs || commutative) && dst_xmm && dst == source) {
      a_.emit(inst_id, dst_promoted->vec, constant);
      return;
    }
    if (!constant_is_rhs && !commutative) {
      a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, constant);
      a_.emit(inst_id, asmjit::x86::xmm0, VarOpF32(rhs));
      if (dst_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst_promoted->vec, asmjit::x86::xmm0);
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(dst), asmjit::x86::xmm0);
      return;
    }
    if (dst_xmm) {
      if (dst != source)
        load_source(dst_promoted->vec);
      a_.emit(inst_id, dst_promoted->vec, constant);
      return;
    }
    load_source(asmjit::x86::xmm0);
    a_.emit(inst_id, asmjit::x86::xmm0, constant);
    a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(dst), asmjit::x86::xmm0);
  }

  void Emitter::FoldFloatBinary64(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                                  std::uint64_t bits, bool constant_is_rhs, bool commutative) {
    const auto constant = abi_.constants->Intern(a_, bits, 8);
    const std::int32_t source = constant_is_rhs ? lhs : rhs;
    const auto* dst_promoted = Promoted(dst);
    const bool dst_xmm = dst_promoted != nullptr && dst_promoted->is_xmm;
    const auto load_source = [&](const asmjit::x86::Vec& target) {
      if (IsXmmPromoted(source))
        a_.emit(asmjit::x86::Inst::kIdMovaps, target, VarOpF64(source));
      else
        a_.emit(asmjit::x86::Inst::kIdMovsd, target, VarOpF64(source));
    };
    if (abi_.avx && dst_xmm) {
      const unsigned vex = VexBinaryId(inst_id);
      if (constant_is_rhs || commutative) {
        const auto* source_promoted = Promoted(source);
        if (source_promoted != nullptr && source_promoted->is_xmm) {
          a_.emit(vex, dst_promoted->vec, source_promoted->vec, constant);
          return;
        }
        load_source(dst_promoted->vec);
        a_.emit(vex, dst_promoted->vec, dst_promoted->vec, constant);
        return;
      }
      a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, constant);
      const auto* rhs_promoted = Promoted(rhs);
      if (rhs_promoted != nullptr && rhs_promoted->is_xmm)
        a_.emit(vex, dst_promoted->vec, asmjit::x86::xmm0, rhs_promoted->vec);
      else
        a_.emit(vex, dst_promoted->vec, asmjit::x86::xmm0, VarOpF64(rhs));
      return;
    }
    if ((constant_is_rhs || commutative) && dst_xmm && dst == source) {
      a_.emit(inst_id, dst_promoted->vec, constant);
      return;
    }
    if (!constant_is_rhs && !commutative) {
      a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, constant);
      a_.emit(inst_id, asmjit::x86::xmm0, VarOpF64(rhs));
      if (dst_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst_promoted->vec, asmjit::x86::xmm0);
      else
        a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(dst), asmjit::x86::xmm0);
      return;
    }
    if (dst_xmm) {
      if (dst != source)
        load_source(dst_promoted->vec);
      a_.emit(inst_id, dst_promoted->vec, constant);
      return;
    }
    load_source(asmjit::x86::xmm0);
    a_.emit(inst_id, asmjit::x86::xmm0, constant);
    a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(dst), asmjit::x86::xmm0);
  }

  void Emitter::FoldConstantModulus32(std::int32_t dst, std::int32_t lhs, std::uint32_t bits) {
    if (IsXmmPromoted(lhs))
      a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, VarOpF32(lhs));
    else
      a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, VarOpF32(lhs));
    a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm1, abi_.constants->Intern(a_, bits, 4));
    a_.mov(kScratch64, asmjit::Imm(reinterpret_cast<std::uint64_t>(static_cast<float (*)(float, float)>(&std::fmodf))));
    a_.call(kScratch64);
    if (IsXmmPromoted(dst))
      a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF32(dst), asmjit::x86::xmm0);
    else
      a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(dst), asmjit::x86::xmm0);
  }

  void Emitter::FoldConstantModulus64(std::int32_t dst, std::int32_t lhs, std::uint64_t bits) {
    if (IsXmmPromoted(lhs))
      a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, VarOpF64(lhs));
    else
      a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, VarOpF64(lhs));
    a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm1, abi_.constants->Intern(a_, bits, 8));
    a_.mov(kScratch64, asmjit::Imm(reinterpret_cast<std::uint64_t>(static_cast<double (*)(double, double)>(&std::fmod))));
    a_.call(kScratch64);
    if (IsXmmPromoted(dst))
      a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF64(dst), asmjit::x86::xmm0);
    else
      a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(dst), asmjit::x86::xmm0);
  }

  void Emitter::FoldAddSubImmediate32(std::int32_t dst, std::int32_t src, std::int32_t imm, bool add) {
    if (imm == 0) {
      FoldCopyVar32(dst, src);
      return;
    }
    const unsigned id = add ? asmjit::x86::Inst::kIdAdd : asmjit::x86::Inst::kIdSub;
    const auto* dst_promoted = Promoted(dst);
    const bool dst_is_gpr = dst_promoted != nullptr && !dst_promoted->is_xmm;
    if (dst_is_gpr) {
      if (dst != src)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
      a_.emit(id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    if (dst == src) {
      a_.emit(id, VarOp32(dst), asmjit::Imm(imm));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(src));
    a_.emit(id, kScratch32, asmjit::Imm(imm));
    if (dst_promoted != nullptr && dst_promoted->is_xmm)
      a_.emit(asmjit::x86::Inst::kIdMovd, dst_promoted->vec, kScratch32);
    else
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch32);
  }

  void Emitter::FoldCopyVar32(std::int32_t dst, std::int32_t src) {
    if (dst == src)
      return;
    const auto* dst_promoted = Promoted(dst);
    const auto* src_promoted = Promoted(src);
    if (dst_promoted != nullptr && dst_promoted->is_xmm) {
      if (src_promoted != nullptr && src_promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst_promoted->vec, src_promoted->vec);
      else if (src_promoted != nullptr)
        a_.emit(asmjit::x86::Inst::kIdMovd, dst_promoted->vec, src_promoted->reg.r32());
      else
        a_.emit(asmjit::x86::Inst::kIdMovd, dst_promoted->vec, Var32(src));
    } else if (src_promoted != nullptr && src_promoted->is_xmm) {
      if (dst_promoted != nullptr)
        a_.emit(asmjit::x86::Inst::kIdMovd, dst_promoted->reg.r32(), src_promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovd, Var32(dst), src_promoted->vec);
    } else if (dst_promoted != nullptr || src_promoted != nullptr) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), VarOp32(src));
    } else {
      a_.mov(kScratch32, Var32(src));
      a_.mov(Var32(dst), kScratch32);
    }
  }

  void Emitter::FoldCopyVar64(std::int32_t dst, std::int32_t src) {
    if (dst == src)
      return;
    const auto* dst_promoted = Promoted(dst);
    const auto* src_promoted = Promoted(src);
    if (dst_promoted != nullptr && dst_promoted->is_xmm) {
      if (src_promoted != nullptr && src_promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, dst_promoted->vec, src_promoted->vec);
      else if (src_promoted != nullptr)
        a_.emit(asmjit::x86::Inst::kIdMovq, dst_promoted->vec, src_promoted->reg);
      else
        a_.emit(asmjit::x86::Inst::kIdMovq, dst_promoted->vec, Var64(src));
    } else if (src_promoted != nullptr && src_promoted->is_xmm) {
      if (dst_promoted != nullptr)
        a_.emit(asmjit::x86::Inst::kIdMovq, dst_promoted->reg, src_promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovq, Var64(dst), src_promoted->vec);
    } else if (dst_promoted != nullptr || src_promoted != nullptr) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(src));
    } else {
      a_.mov(kScratch64, Var64(src));
      a_.mov(Var64(dst), kScratch64);
    }
  }

  void Emitter::FoldAddSubImmediate64(std::int32_t dst, std::int32_t src, std::int64_t imm, bool add) {
    if (imm == 0) {
      FoldCopyVar64(dst, src);
      return;
    }
    const unsigned id = add ? asmjit::x86::Inst::kIdAdd : asmjit::x86::Inst::kIdSub;
    const bool fits_imm32 = imm >= std::numeric_limits<std::int32_t>::min() &&
                            imm <= std::numeric_limits<std::int32_t>::max();
    const auto* dst_promoted = Promoted(dst);
    const bool dst_is_gpr = dst_promoted != nullptr && !dst_promoted->is_xmm;
    if (dst_is_gpr) {
      if (dst != src)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(src));
      if (fits_imm32) {
        a_.emit(id, VarOp64(dst), asmjit::Imm(static_cast<std::int32_t>(imm)));
      } else {
        a_.mov(kScratch2_64, asmjit::Imm(static_cast<std::uint64_t>(imm)));
        a_.emit(id, VarOp64(dst), kScratch2_64);
      }
      return;
    }
    if (dst == src) {
      if (fits_imm32) {
        a_.emit(id, VarOp64(dst), asmjit::Imm(static_cast<std::int32_t>(imm)));
      } else {
        a_.mov(kScratch2_64, asmjit::Imm(static_cast<std::uint64_t>(imm)));
        a_.emit(id, VarOp64(dst), kScratch2_64);
      }
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(src));
    if (fits_imm32) {
      a_.emit(id, kScratch64, asmjit::Imm(static_cast<std::int32_t>(imm)));
    } else {
      a_.mov(kScratch2_64, asmjit::Imm(static_cast<std::uint64_t>(imm)));
      a_.emit(id, kScratch64, kScratch2_64);
    }
    if (dst_promoted != nullptr && dst_promoted->is_xmm)
      a_.emit(asmjit::x86::Inst::kIdMovq, dst_promoted->vec, kScratch64);
    else
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), kScratch64);
  }

  void Emitter::FoldMultiplyImmediate64(std::int32_t dst, std::int32_t src, std::uint64_t imm) {
    if (imm == 0) {
      StoreVarImm64(dst, 0);
      return;
    }
    if (imm == 1) {
      if (dst != src) {
        if (IsXmmPromoted(dst) || IsXmmPromoted(src)) {
          LoadVarBits64(src, kScratch64);
          StoreVarBits64(dst, kScratch64);
        } else if (IsPromoted(dst) || IsPromoted(src)) {
          a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), VarOp64(src));
        } else {
          a_.mov(kScratch64, Var64(src));
          a_.mov(Var64(dst), kScratch64);
        }
      }
      return;
    }
    const auto* dst_promoted = Promoted(dst);
    const auto* src_promoted = Promoted(src);
    const bool dst_is_gpr = dst_promoted != nullptr && !dst_promoted->is_xmm;
    const bool src_is_gpr = src_promoted != nullptr && !src_promoted->is_xmm;
    const auto signed_imm = static_cast<std::int64_t>(imm);
    const bool fits_simm32 = signed_imm >= std::numeric_limits<std::int32_t>::min() &&
                             signed_imm <= std::numeric_limits<std::int32_t>::max();
    if ((imm == 3 || imm == 5 || imm == 9) && dst_is_gpr && src_is_gpr) {
      const unsigned shift = imm == 3 ? 1u : (imm == 5 ? 2u : 3u);
      a_.lea(dst_promoted->reg, asmjit::x86::ptr(src_promoted->reg, src_promoted->reg, shift));
      return;
    }
    if (imm == static_cast<std::uint64_t>(-1) && dst_is_gpr && dst == src) {
      a_.neg(dst_promoted->reg);
      return;
    }
    if (imm > 0 && (imm & (imm - 1)) == 0 && dst_is_gpr) {
      int shift = 0;
      for (std::uint64_t v = imm; v > 1; v >>= 1)
        ++shift;
      EmitShiftImmediate64(asmjit::x86::Inst::kIdShl, dst, src, shift);
      return;
    }
    if (dst_is_gpr) {
      if (fits_simm32) {
        a_.emit(asmjit::x86::Inst::kIdImul, dst_promoted->reg, VarOp64(src),
                asmjit::Imm(static_cast<std::int32_t>(signed_imm)));
        return;
      }
      if (dst != src)
        a_.emit(asmjit::x86::Inst::kIdMov, dst_promoted->reg, VarOp64(src));
      a_.mov(kScratch2_64, asmjit::Imm(imm));
      a_.imul(dst_promoted->reg, kScratch2_64);
      return;
    }
    if (fits_simm32) {
      a_.emit(asmjit::x86::Inst::kIdImul, kScratch64, VarOp64(src),
              asmjit::Imm(static_cast<std::int32_t>(signed_imm)));
    } else {
      a_.mov(kScratch2_64, asmjit::Imm(imm));
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(src));
      a_.imul(kScratch64, kScratch2_64);
    }
    if (dst_promoted != nullptr && dst_promoted->is_xmm)
      a_.emit(asmjit::x86::Inst::kIdMovq, dst_promoted->vec, kScratch64);
    else
      a_.mov(Var64(dst), kScratch64);
  }

  bool Emitter::IsXmmPromoted(std::int32_t var) const noexcept {
    const auto* promoted = Promoted(var);
    return promoted != nullptr && promoted->is_xmm;
  }

  asmjit::Operand Emitter::VarOpF32(std::int32_t var) const noexcept {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        return asmjit::Operand(promoted->vec);
      assert(false);
    }
    return asmjit::Operand(asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)));
  }

  asmjit::Operand Emitter::VarOpF64(std::int32_t var) const noexcept {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        return asmjit::Operand(promoted->vec);
      assert(false);
    }
    return asmjit::Operand(asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::LoadVarBits32(std::int32_t var, const asmjit::x86::Gp& dst) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovd, dst.r32(), promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMov, dst.r32(), promoted->reg.r32());
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, dst.r32(), asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::StoreVarBits32(std::int32_t var, const asmjit::x86::Gp& src) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, src.r32());
      else
        a_.emit(asmjit::x86::Inst::kIdMov, promoted->reg.r32(), src.r32());
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)), src.r32());
  }

  void Emitter::LoadVarBits64(std::int32_t var, const asmjit::x86::Gp& dst) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovq, dst, promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMov, dst, promoted->reg);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, dst, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)));
  }

  void Emitter::StoreVarBits64(std::int32_t var, const asmjit::x86::Gp& src) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovq, promoted->vec, src);
      else
        a_.emit(asmjit::x86::Inst::kIdMov, promoted->reg, src);
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)), src);
  }

  void Emitter::StoreVarImm32(std::int32_t var, std::uint32_t imm) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm) {
        if (abi_.constants != nullptr) {
          a_.emit(asmjit::x86::Inst::kIdMovss, promoted->vec, abi_.constants->Intern(a_, imm, 4));
        } else {
          a_.mov(kScratch32, asmjit::Imm(imm));
          a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, kScratch32);
        }
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, promoted->reg.r32(), asmjit::Imm(imm));
      }
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::dword_ptr(abi_.fp, VarDisp(var)), asmjit::Imm(imm));
  }

  void Emitter::StoreVarImm64(std::int32_t var, std::uint64_t imm) {
    if (const auto* promoted = Promoted(var)) {
      if (promoted->is_xmm) {
        if (abi_.constants != nullptr) {
          a_.emit(asmjit::x86::Inst::kIdMovsd, promoted->vec, abi_.constants->Intern(a_, imm, 8));
        } else {
          a_.mov(kScratch64, asmjit::Imm(imm));
          a_.emit(asmjit::x86::Inst::kIdMovq, promoted->vec, kScratch64);
        }
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, promoted->reg, asmjit::Imm(imm));
      }
      return;
    }
    const auto signed_imm = static_cast<std::int64_t>(imm);
    if (signed_imm >= std::numeric_limits<std::int32_t>::min() &&
        signed_imm <= std::numeric_limits<std::int32_t>::max()) {
      a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)),
              asmjit::Imm(static_cast<std::int32_t>(signed_imm)));
      return;
    }
    a_.mov(kScratch64, asmjit::Imm(imm));
    a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::qword_ptr(abi_.fp, VarDisp(var)), kScratch64);
  }

  namespace {
    struct MagicU32 {
      bool power_of_two = false;
      std::uint8_t shift = 0; // for power-of-two
      std::uint64_t magic = 0;
      std::uint8_t total_shift = 0; // k = 32 + ceil(log2 d)
    };

    [[nodiscard]] MagicU32 ComputeMagicU32(std::uint32_t d) noexcept {
      MagicU32 result;
      if ((d & (d - 1)) == 0) {
        result.power_of_two = true;
        result.shift = static_cast<std::uint8_t>(std::countr_zero(d));
        return result;
      }
      const int l = 32 - std::countl_zero(d);
      const int k = 32 + l;
      const std::uint64_t all_ones = k == 64 ? ~0ull : ((1ull << k) - 1);
      result.magic = all_ones / d + 1;
      result.total_shift = static_cast<std::uint8_t>(k);
      return result;
    }

    struct MagicU64 {
      bool power_of_two = false;
      std::uint8_t shift = 0;
      std::uint64_t magic = 0; // low 64 bits of M = 2^64 + magic
      std::uint8_t l = 0;      // ceil(log2 d)
    };

    [[nodiscard]] MagicU64 ComputeMagicU64(std::uint64_t d) noexcept {
      MagicU64 result;
      if ((d & (d - 1)) == 0) {
        result.power_of_two = true;
        result.shift = static_cast<std::uint8_t>(std::countr_zero(d));
        return result;
      }
      const int l = 64 - std::countl_zero(d);
      result.l = static_cast<std::uint8_t>(l);
      // M = ceil(2^(64+l) / d) = 2^64 + (floor((2^(64+l)-1)/d) + 1 - 2^64).
      // Compute the low part with a 128/64 division of a value whose quotient fits 64 bits.
      const std::uint64_t a = (l == 64 ? 0ull : (1ull << l)) - d; // 2^l - d, in (0, d)
#if defined(_MSC_VER)
      std::uint64_t rem = 0;
      const std::uint64_t q = _udiv128(a - 1, ~0ull, d, &rem);
      result.magic = q + 1;
#else
      // Portable fallback: binary long division of ((a-1)<<64 | ~0) by d.
      const unsigned __int128 numerator = (static_cast<unsigned __int128>(a - 1) << 64) | ~0ull;
      result.magic = static_cast<std::uint64_t>(numerator / d) + 1;
#endif
      return result;
    }
  } // namespace

  void Emitter::EmitConstantDivMod32(std::int32_t dst, std::int32_t lhs, std::uint32_t divisor, bool is_signed,
                                     bool remainder) {
    const auto store_eax = [&](const asmjit::x86::Gp& reg) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), reg.r32());
    };

    std::uint32_t d = divisor;
    bool divisor_negative = false;
    if (is_signed) {
      divisor_negative = (static_cast<std::int32_t>(divisor) < 0);
      d = divisor_negative ? (0u - divisor) : divisor;
    }

    const MagicU32 magic = ComputeMagicU32(d);

    // Computes unsigned quotient of the value currently in eax (with eax<2^32) by d; result in eax.
    const auto unsigned_quotient_in_eax = [&]() {
      if (magic.power_of_two) {
        if (magic.shift != 0)
          a_.shr(kScratch32, magic.shift);
        return;
      }
      a_.mov(kScratch2_64, asmjit::Imm(magic.magic));
      a_.mul(kScratch2_64);
      if (magic.total_shift == 64) {
        a_.mov(kScratch32, asmjit::x86::edx);
      } else {
        a_.shrd(kScratch64, asmjit::x86::rdx, magic.total_shift);
      }
    };

    if (is_signed) {
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
      a_.mov(kScratch2_32, kScratch32);
      a_.sar(kScratch2_32, 31);
      a_.xor_(kScratch32, kScratch2_32);
      a_.sub(kScratch32, kScratch2_32); // abs(lhs), unsigned
    } else {
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
    }

    unsigned_quotient_in_eax();

    if (!remainder) {
      if (is_signed) {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(lhs));
        a_.sar(kScratch2_32, 31);
        if (divisor_negative)
          a_.not_(kScratch2_32);
        a_.xor_(kScratch32, kScratch2_32);
        a_.sub(kScratch32, kScratch2_32);
      }
      store_eax(kScratch64);
      return;
    }

    if (is_signed) {
      // Signed quotient in eax, needed for the remainder.
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(lhs));
      a_.sar(kScratch2_32, 31);
      if (divisor_negative)
        a_.not_(kScratch2_32);
      a_.xor_(kScratch32, kScratch2_32);
      a_.sub(kScratch32, kScratch2_32);
      a_.mov(kScratch2_32, asmjit::Imm(divisor));
      a_.imul(kScratch32, kScratch2_32);
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(lhs));
      a_.sub(kScratch2_32, kScratch32);
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch2_32);
      return;
    }

    if (magic.power_of_two) {
      const std::uint32_t mask = d - 1;
      if (mask == 0) {
        a_.xor_(kScratch32, kScratch32);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, VarOp32(lhs));
        if (mask <= 0x7FFFFFFFu) {
          a_.and_(kScratch32, asmjit::Imm(mask));
        } else {
          a_.mov(kScratch2_32, asmjit::Imm(mask));
          a_.and_(kScratch32, kScratch2_32);
        }
      }
      store_eax(kScratch64);
      return;
    }

    // q in eax -> q*d low 32, x - q*d.
    a_.mov(kScratch2_32, asmjit::Imm(divisor));
    a_.imul(kScratch32, kScratch2_32);
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(lhs));
    a_.sub(kScratch2_32, kScratch32);
    a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(dst), kScratch2_32);
  }

  void Emitter::EmitConstantDivMod64(std::int32_t dst, std::int32_t lhs, std::uint64_t divisor, bool is_signed,
                                     bool remainder) {
    const auto store_rax = [&](const asmjit::x86::Gp& reg) {
      a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(dst), reg);
    };

    std::uint64_t d = divisor;
    bool divisor_negative = false;
    if (is_signed) {
      divisor_negative = (static_cast<std::int64_t>(divisor) < 0);
      d = divisor_negative ? (0ull - divisor) : divisor;
    }
    const MagicU64 magic = ComputeMagicU64(d);

    const auto load_abs_or_unsigned = [&]() {
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
      if (is_signed) {
        a_.mov(kScratch2_64, kScratch64);
        a_.sar(kScratch2_64, 63);
        a_.xor_(kScratch64, kScratch2_64);
        a_.sub(kScratch64, kScratch2_64);
      }
    };

    // Computes unsigned quotient of the value currently in rax by d; result in rax.
    const auto unsigned_quotient_in_rax = [&]() {
      if (magic.power_of_two) {
        if (magic.shift != 0)
          a_.shr(kScratch64, magic.shift);
        return;
      }
      a_.mov(kScratch2_64, asmjit::Imm(magic.magic));
      a_.mul(kScratch2_64); // rdx = hi(x * m)
      load_abs_or_unsigned(); // reload x into rax
      a_.add(kScratch64, asmjit::x86::rdx);
      if (magic.l == 64) {
        a_.setc(asmjit::x86::al);
        a_.movzx(kScratch32, asmjit::x86::al);
      } else {
        a_.setc(asmjit::x86::cl);
        a_.movzx(kScratch2_32, asmjit::x86::cl);
        a_.shr(kScratch64, magic.l);
        a_.shl(kScratch2_64, static_cast<std::int32_t>(64 - magic.l));
        a_.or_(kScratch64, kScratch2_64);
      }
    };

    load_abs_or_unsigned();
    unsigned_quotient_in_rax();

    if (is_signed) {
      // Apply quotient sign: sign(lhs) XOR sign(divisor).
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_64, VarOp64(lhs));
      a_.sar(kScratch2_64, 63);
      if (divisor_negative)
        a_.not_(kScratch2_64);
      a_.xor_(kScratch64, kScratch2_64);
      a_.sub(kScratch64, kScratch2_64);
    }

    if (!remainder) {
      store_rax(kScratch64);
      return;
    }

    if (!is_signed && magic.power_of_two) {
      const std::uint64_t mask = d - 1;
      if (mask == 0) {
        a_.xor_(kScratch64, kScratch64);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
        a_.mov(kScratch2_64, asmjit::Imm(mask));
        a_.and_(kScratch64, kScratch2_64);
      }
      store_rax(kScratch64);
      return;
    }

    // Signed quotient in rax (or unsigned non-power q in rax): remainder = x - q*divisor.
    a_.mov(asmjit::x86::rdx, kScratch64);
    a_.mov(kScratch2_64, asmjit::Imm(divisor));
    a_.imul(asmjit::x86::rdx, kScratch2_64);
    a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, VarOp64(lhs));
    a_.sub(kScratch64, asmjit::x86::rdx);
    store_rax(kScratch64);
  }

  void Emitter::EmitFloatBinary32(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                                  bool commutative) {
    const bool dst_is_xmm = IsXmmPromoted(dst);
    if (abi_.avx && dst_is_xmm) {
      const auto* dst_p = Promoted(dst);
      const auto* lhs_p = Promoted(lhs);
      const auto* rhs_p = Promoted(rhs);
      const auto rhs_op = VarOpF32(rhs);
      const auto lhs_op = VarOpF32(lhs);
      const unsigned vex = VexBinaryId(inst_id);
      if (lhs_p != nullptr && lhs_p->is_xmm) {
        a_.emit(vex, dst_p->vec, lhs_p->vec, rhs_op);
        return;
      }
      if (commutative && rhs_p != nullptr && rhs_p->is_xmm) {
        a_.emit(vex, dst_p->vec, rhs_p->vec, lhs_op);
        return;
      }
      if (lhs_p != nullptr && !lhs_p->is_xmm) {
        a_.emit(asmjit::x86::Inst::kIdMovd, asmjit::x86::xmm0, lhs_p->reg.r32());
      } else {
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, lhs_op);
      }
      a_.emit(vex, dst_p->vec, asmjit::x86::xmm0, rhs_op);
      return;
    }
    if (dst_is_xmm && dst == lhs) {
      a_.emit(inst_id, VarOpF32(dst), VarOpF32(rhs));
      return;
    }
    if (dst_is_xmm && commutative && dst == rhs) {
      a_.emit(inst_id, VarOpF32(dst), VarOpF32(lhs));
      return;
    }
    if (dst_is_xmm && dst != rhs) {
      const auto* lhs_promoted = Promoted(lhs);
      if (lhs_promoted != nullptr && lhs_promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF32(dst), VarOpF32(lhs));
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(dst), VarOpF32(lhs));
      a_.emit(inst_id, VarOpF32(dst), VarOpF32(rhs));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, VarOpF32(lhs));
    a_.emit(inst_id, asmjit::x86::xmm0, VarOpF32(rhs));
    a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(dst), asmjit::x86::xmm0);
  }

  void Emitter::EmitFloatBinary64(unsigned inst_id, std::int32_t dst, std::int32_t lhs, std::int32_t rhs,
                                  bool commutative) {
    const bool dst_is_xmm = IsXmmPromoted(dst);
    if (abi_.avx && dst_is_xmm) {
      const auto* dst_p = Promoted(dst);
      const auto* lhs_p = Promoted(lhs);
      const auto* rhs_p = Promoted(rhs);
      const auto rhs_op = VarOpF64(rhs);
      const auto lhs_op = VarOpF64(lhs);
      const unsigned vex = VexBinaryId(inst_id);
      if (lhs_p != nullptr && lhs_p->is_xmm) {
        a_.emit(vex, dst_p->vec, lhs_p->vec, rhs_op);
        return;
      }
      if (commutative && rhs_p != nullptr && rhs_p->is_xmm) {
        a_.emit(vex, dst_p->vec, rhs_p->vec, lhs_op);
        return;
      }
      if (lhs_p != nullptr && !lhs_p->is_xmm) {
        a_.emit(asmjit::x86::Inst::kIdMovq, asmjit::x86::xmm0, lhs_p->reg);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, lhs_op);
      }
      a_.emit(vex, dst_p->vec, asmjit::x86::xmm0, rhs_op);
      return;
    }
    if (dst_is_xmm && dst == lhs) {
      a_.emit(inst_id, VarOpF64(dst), VarOpF64(rhs));
      return;
    }
    if (dst_is_xmm && commutative && dst == rhs) {
      a_.emit(inst_id, VarOpF64(dst), VarOpF64(lhs));
      return;
    }
    if (dst_is_xmm && dst != rhs) {
      const auto* lhs_promoted = Promoted(lhs);
      if (lhs_promoted != nullptr && lhs_promoted->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF64(dst), VarOpF64(lhs));
      else
        a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(dst), VarOpF64(lhs));
      a_.emit(inst_id, VarOpF64(dst), VarOpF64(rhs));
      return;
    }
    a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, VarOpF64(lhs));
    a_.emit(inst_id, asmjit::x86::xmm0, VarOpF64(rhs));
    a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(dst), asmjit::x86::xmm0);
  }

  void Emitter::EmitCompareToValueRegister(const asmjit::Operand& lhs, const asmjit::Operand& rhs, bool is_signed) {
    // The interpreter's comparisons produce -1, 0 or 1 in the value register. Two setcc results are
    // subtracted as bytes so the value's sign bit is already the right one; movsx widens it in one
    // instruction and leaves the flags describing the stored value.
    static_cast<void>(a_.emit(asmjit::x86::Inst::kIdCmp, lhs, rhs));

    if (is_signed) {
      a_.setg(asmjit::x86::cl);
      a_.setl(abi_.value.r8());
    } else {
      a_.seta(asmjit::x86::cl);
      a_.setb(abi_.value.r8());
    }

    a_.sub(asmjit::x86::cl, abi_.value.r8());
    a_.movsx(ValueRegister32(), asmjit::x86::cl);
  }

  void Emitter::EmitTestToValueRegister(const asmjit::Operand& value, bool is_signed) {
    if (value.is_reg()) {
      a_.emit(asmjit::x86::Inst::kIdTest, value, value);
    } else {
      a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, value);
      a_.test(kScratch32, kScratch32);
    }
    if (is_signed) {
      a_.setg(asmjit::x86::cl);
      a_.setl(abi_.value.r8());
    } else {
      a_.seta(asmjit::x86::cl);
      a_.setb(abi_.value.r8());
    }
    a_.sub(asmjit::x86::cl, abi_.value.r8());
    a_.movsx(ValueRegister32(), asmjit::x86::cl);
  }

  void Emitter::EmitFloatCompareToValueRegister(const asmjit::Operand& lhs, const asmjit::Operand& rhs,
                                                 bool is_double, bool lhs_in_xmm) {
    // The interpreter compares floats with `<` rather than by subtracting, so that infinities order
    // correctly - and so that an unordered comparison (a NaN on either side) falls through to the
    // "+1" branch rather than reading as equal. `cmpps`/`cmpsd` reproduce both properties: the
    // ordered-equal and ordered-less predicates are false for NaN, which is exactly want we want.
    //
    // The result is assembled arithmetically rather than with branches, since a script comparison
    // inside a loop is the case worth compiling in the first place:
    //
    //     result = (not (equal or less)) - less
    //
    // which is -1 when less, 0 when equal, 1 when greater, and 1 when unordered.
    if (is_double) {
      if (lhs_in_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, lhs);
      else
        a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, lhs);
      a_.movaps(asmjit::x86::xmm2, asmjit::x86::xmm0);
      a_.emit(asmjit::x86::Inst::kIdCmpsd, asmjit::x86::xmm2, rhs, 0); // ordered equal
      a_.emit(asmjit::x86::Inst::kIdCmpsd, asmjit::x86::xmm0, rhs, 1); // ordered less-than
    } else {
      if (lhs_in_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, lhs);
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, lhs);
      a_.movaps(asmjit::x86::xmm2, asmjit::x86::xmm0);
      a_.emit(asmjit::x86::Inst::kIdCmpss, asmjit::x86::xmm2, rhs, 0);
      a_.emit(asmjit::x86::Inst::kIdCmpss, asmjit::x86::xmm0, rhs, 1);
    }

    a_.movd(kScratch32, asmjit::x86::xmm2);
    a_.movd(asmjit::x86::edx, asmjit::x86::xmm0);

    // Each predicate produced a full mask, so masking off one bit turns it into the 0/1 the
    // arithmetic above needs.
    a_.and_(kScratch32, 1);
    a_.and_(asmjit::x86::edx, 1);

    a_.or_(kScratch32, asmjit::x86::edx);
    a_.xor_(kScratch32, 1);
    a_.sub(kScratch32, asmjit::x86::edx);

    a_.mov(ValueRegister32(), kScratch32);
  }

  // The label is created on the *first* guard of an instruction and reused by any that follow, which is
  // what makes two guards share one exit.
  //
  // Unconditionally creating one here is a bug, and one that is silent in a way worth spelling out.
  // asmjit writes a displacement of zero for a label it has not bound yet and patches it when the label
  // is bound ("Emit dummy zeros, must be patched later", x86_assembler.cpp) - so a second guard that
  // overwrote the label left the first guard's branch encoded as `jcc +0`, which is a jump to the next
  // instruction: the check quietly did nothing. It does not fail to assemble, it does not leave an
  // unresolved fixup for anything to notice, and the fast path never takes the branch, so nothing
  // observes it until the fault it was supposed to catch happens. `asBC_COPY` is the only instruction
  // with two guards, and its destination-pointer check was inert for exactly this reason.
  void Emitter::EmitNullGuard(const asmjit::x86::Mem& pointer, asmjit::Label* out_fault) {
    if (!out_fault->is_valid())
      *out_fault = a_.new_label();
    a_.cmp(pointer, 0);
    a_.je(*out_fault);
  }

  void Emitter::EmitNullGuard(const asmjit::x86::Gp& pointer, asmjit::Label* out_fault) {
    if (!out_fault->is_valid())
      *out_fault = a_.new_label();
    a_.test(pointer, pointer);
    a_.je(*out_fault);
  }

  // The interpreter's overflow test for the exponent operations is `r == HUGE_VAL || isinf(r)`, and
  // the first term is already inside the second - HUGE_VAL is an infinity - so the test is `isinf(r)`
  // and nothing more. `isinf` is a macro over a comparison on this platform rather than a call, but
  // spelling it out here is what keeps that true: what it compiles to is this test, and reading it
  // as `isinf` in the emitted code would be reading it as whatever the CRT decides today.
  //
  // An infinity is a floating point number whose exponent field is all ones and whose mantissa is
  // zero. Shifting the whole word left by one drops the sign, which collapses +inf and -inf onto the
  // same value without touching any other number: a finite value's shifted exponent is below the all
  // ones pattern, and a NaN's shifted mantissa is not zero. So one shift turns a signed test into an
  // equality against a single constant.
  void Emitter::EmitInfinityGuard(bool is_wide, asmjit::Label* out_fault) {
    // Created on first use for the same reason the two above are, rather than because any instruction
    // reaches this twice today.
    if (!out_fault->is_valid())
      *out_fault = a_.new_label();

    if (!is_wide) {
      // 0x7F800000 is +inf and 0xFF800000 is -inf; both shift to 0xFF000000. The constant is written
      // as the signed 32-bit it encodes to, which is the form `cmp` takes without the assembler
      // having to decide whether an unsigned one is meant to sign-extend.
      a_.movd(kScratch2_32, asmjit::x86::xmm0);
      a_.add(kScratch2_32, kScratch2_32);
      a_.cmp(kScratch2_32, asmjit::Imm(static_cast<std::int32_t>(0xFF000000u)));
      a_.je(*out_fault);
      return;
    }

    // The wide form needs its constant in a register: `cmp` takes a sign-extended 32-bit immediate
    // and 0xFFE0000000000000 does not fit one.
    a_.movq(kScratch2_64, asmjit::x86::xmm0);
    a_.add(kScratch2_64, kScratch2_64);
    a_.mov(kScratch64, asmjit::Imm(0xFFE0000000000000ull));
    a_.cmp(kScratch2_64, kScratch64);
    a_.je(*out_fault);
  }

  void Emitter::EmitMemoryThroughBase(AngelScript::asEBCInstr memory_opcode, std::int32_t var,
                                      const asmjit::x86::Gp& base, std::int32_t disp) {
    const auto* promoted = Promoted(var);
    switch (memory_opcode) {
    case AngelScript::asBC_RDR1:
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.movzx(promoted->reg.r32(), asmjit::x86::byte_ptr(base, disp));
      } else {
        a_.movzx(kScratch2_32, asmjit::x86::byte_ptr(base, disp));
        if (promoted != nullptr)
          a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, kScratch2_32);
        else
          a_.mov(Var32(var), kScratch2_32);
      }
      break;
    case AngelScript::asBC_RDR2:
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.movzx(promoted->reg.r32(), asmjit::x86::word_ptr(base, disp));
      } else {
        a_.movzx(kScratch2_32, asmjit::x86::word_ptr(base, disp));
        if (promoted != nullptr)
          a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, kScratch2_32);
        else
          a_.mov(Var32(var), kScratch2_32);
      }
      break;
    case AngelScript::asBC_RDR4:
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, asmjit::x86::dword_ptr(base, disp));
        else
          a_.mov(promoted->reg.r32(), asmjit::x86::dword_ptr(base, disp));
      } else {
        a_.mov(kScratch2_32, asmjit::x86::dword_ptr(base, disp));
        a_.mov(Var32(var), kScratch2_32);
      }
      break;
    case AngelScript::asBC_RDR8:
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovq, promoted->vec, asmjit::x86::qword_ptr(base, disp));
        else
          a_.mov(promoted->reg, asmjit::x86::qword_ptr(base, disp));
      } else {
        a_.mov(kScratch2_64, asmjit::x86::qword_ptr(base, disp));
        a_.mov(Var64(var), kScratch2_64);
      }
      break;
    case AngelScript::asBC_WRTV1:
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(asmjit::x86::byte_ptr(base, disp), promoted->reg.r8());
      } else {
        if (promoted != nullptr)
          a_.emit(asmjit::x86::Inst::kIdMovd, kScratch2_32, promoted->vec);
        else
          LoadVarBits32(var, kScratch2_64);
        a_.mov(asmjit::x86::byte_ptr(base, disp), asmjit::x86::cl);
      }
      break;
    case AngelScript::asBC_WRTV2:
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(asmjit::x86::word_ptr(base, disp), promoted->reg.r16());
      } else {
        if (promoted != nullptr)
          a_.emit(asmjit::x86::Inst::kIdMovd, kScratch2_32, promoted->vec);
        else
          LoadVarBits32(var, kScratch2_64);
        a_.mov(asmjit::x86::word_ptr(base, disp), asmjit::x86::cx);
      }
      break;
    case AngelScript::asBC_WRTV4:
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovd, asmjit::x86::dword_ptr(base, disp), promoted->vec);
        else
          a_.mov(asmjit::x86::dword_ptr(base, disp), promoted->reg.r32());
      } else {
        LoadVarBits32(var, kScratch2_64);
        a_.mov(asmjit::x86::dword_ptr(base, disp), kScratch2_32);
      }
      break;
    case AngelScript::asBC_WRTV8:
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovq, asmjit::x86::qword_ptr(base, disp), promoted->vec);
        else
          a_.mov(asmjit::x86::qword_ptr(base, disp), promoted->reg);
      } else {
        LoadVarBits64(var, kScratch2_64);
        a_.mov(asmjit::x86::qword_ptr(base, disp), kScratch2_64);
      }
      break;
    default:
      break;
    }
  }

  Emitter::Outcome Emitter::EmitRObjMemoryFused(AngelScript::asEBCInstr memory_opcode, std::int32_t var,
                                                 std::int32_t base_var, std::int32_t member_disp,
                                                 asmjit::Label* out_fault) {
    if (Promoted(base_var) != nullptr)
      return Outcome::Unsupported;
    a_.mov(kScratch64, Var64(base_var));
    EmitNullGuard(kScratch64, out_fault);
    if (member_disp != 0)
      a_.add(kScratch64, member_disp);
    EmitMemoryThroughBase(memory_opcode, var, kScratch64, 0);
    return Outcome::TranslatedWithFaultRoute;
  }

  Emitter::Outcome Emitter::EmitThisMemoryFused(AngelScript::asEBCInstr memory_opcode, std::int32_t var,
                                                 std::int32_t this_disp, asmjit::Label* out_fault) {
    const bool needs_guard = !this_checked_;
    asmjit::x86::Gp base;
    if (const auto* this_ptr = Promoted(0); this_ptr != nullptr && !this_ptr->is_xmm) {
      if (needs_guard) {
        EmitNullGuard(this_ptr->reg, out_fault);
        this_checked_ = true;
      }
      base = this_ptr->reg;
    } else {
      if (needs_guard) {
        EmitNullGuard(asmjit::x86::qword_ptr(abi_.fp), out_fault);
        this_checked_ = true;
      }
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.fp));
      base = kScratch64;
    }

    EmitMemoryThroughBase(memory_opcode, var, base, this_disp);
    return needs_guard ? Outcome::TranslatedWithFaultRoute : Outcome::Translated;
  }

  bool Emitter::EmitGlobalRmw(std::int32_t var, std::uintptr_t address, AngelScript::asEBCInstr opcode,
                              std::uint32_t imm_bits) {
    const auto* slot = AddressSlot(address);
    if (slot == nullptr)
      return false;
    const auto* promoted = Promoted(var);
    switch (opcode) {
    case AngelScript::asBC_ADDIi:
    case AngelScript::asBC_SUBIi:
    case AngelScript::asBC_MULIi: {
      if (promoted != nullptr && promoted->is_xmm)
        return false;
      const auto value = promoted != nullptr ? promoted->reg.r32() : kScratch32;
      a_.emit(asmjit::x86::Inst::kIdMov, value, asmjit::x86::dword_ptr(slot->reg));
      if (opcode == AngelScript::asBC_MULIi) {
        a_.emit(asmjit::x86::Inst::kIdImul, value, value, asmjit::Imm(static_cast<std::int32_t>(imm_bits)));
      } else {
        const unsigned id = opcode == AngelScript::asBC_ADDIi ? asmjit::x86::Inst::kIdAdd
                                                              : asmjit::x86::Inst::kIdSub;
        a_.emit(id, value, asmjit::Imm(static_cast<std::int32_t>(imm_bits)));
      }
      a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::dword_ptr(slot->reg), value);
      if (promoted == nullptr)
        a_.mov(Var32(var), kScratch32);
      a_.mov(ValueRegister64(), slot->reg);
      return true;
    }
    case AngelScript::asBC_ADDIf:
    case AngelScript::asBC_SUBIf:
    case AngelScript::asBC_MULIf: {
      if (promoted != nullptr && !promoted->is_xmm)
        return false;
      const unsigned id = opcode == AngelScript::asBC_ADDIf
                              ? asmjit::x86::Inst::kIdAddss
                              : (opcode == AngelScript::asBC_SUBIf ? asmjit::x86::Inst::kIdSubss
                                                                   : asmjit::x86::Inst::kIdMulss);
      asmjit::Operand target = asmjit::Operand(asmjit::x86::xmm0);
      if (promoted != nullptr)
        target = asmjit::Operand(promoted->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, asmjit::x86::dword_ptr(slot->reg));
      asmjit::Operand constant;
      if (abi_.constants != nullptr) {
        constant = asmjit::Operand(abi_.constants->Intern(a_, imm_bits, 4));
      } else {
        a_.mov(kScratch32, asmjit::Imm(imm_bits));
        a_.pxor(asmjit::x86::xmm1, asmjit::x86::xmm1);
        a_.movd(asmjit::x86::xmm1, kScratch32);
        constant = asmjit::Operand(asmjit::x86::xmm1);
      }
      a_.emit(id, target, constant);
      if (promoted != nullptr) {
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::dword_ptr(slot->reg), promoted->vec);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::dword_ptr(slot->reg), asmjit::x86::xmm0);
        a_.emit(asmjit::x86::Inst::kIdMovss, Var32(var), asmjit::x86::xmm0);
      }
      a_.mov(ValueRegister64(), slot->reg);
      return true;
    }
    default:
      return false;
    }
  }

  Emitter::Outcome Emitter::Emit(const Instruction& ins, asmjit::Label* out_fault) {
    switch (ins.opcode()) {
      // ----------------------------------------------------------------------
      // The JIT's own entry marker
      // ----------------------------------------------------------------------
    case AngelScript::asBC_JitEntry:
      // A no-op once execution is already inside compiled code. The instruction exists so the
      // interpreter has somewhere to hand off from, and everything the handler does - save the
      // registers, call the compiled function, reload them - is what entering this code already did.
      // The one effect worth keeping is on the program pointer, and that is set by whichever exit
      // this block eventually takes.
      //
      // Reaching one here means a branch targets a JitEntry rather than its successor; the successor
      // is declared a block start of its own, so the block ends at the next instruction either way.
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Stack and pointer movement
      // ----------------------------------------------------------------------
      //
      // `sp` is a byte address, matching `regs->stackPointer`, so a dword push moves it four bytes
      // and a pointer push eight - not the one and two the interpreter's `asDWORD*` arithmetic moves
      // it by, which is the same distance spelled differently.
    case AngelScript::asBC_PopPtr:
      a_.add(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      return Outcome::Translated;

    case AngelScript::asBC_PshNull:
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), 0);
      return Outcome::Translated;

    case AngelScript::asBC_PopRPtr:
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(ValueRegister64(), kScratch64);
      a_.add(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      return Outcome::Translated;

    case AngelScript::asBC_PshRPtr:
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), ValueRegister64());
      return Outcome::Translated;

    case AngelScript::asBC_SwapPtr:
      // Translated. Its one site is as_compiler.cpp:17359, in the `DoesReturnOnStack() && !useVariable`
      // branch of a call - the comment there says "Sometimes the value types are allocated on the
      // heap", and that is the whole of the requirement: a value type the compiler decided to allocate
      // rather than place on the stack. The call then arrives with the result buffer's address pushed
      // after the object's, and the two have to be exchanged because the callee reads them
      // positionally.
      //
      // What decides whether this is reached is `asEP_OPTIMIZE_BYTECODE`, and the mechanism is narrower
      // than "the optimizer removes it": `asCByteCode::CanBeSwapped` (as_bytecode.cpp:305) folds the
      // exchange away only when the two instructions under it are `PshNull`, `PshVPtr` or `PSF` - that
      // is, when both addresses are statically known and the exchange can be done at compile time. A
      // shape whose two predecessors are anything else keeps the instruction, and gets this case.
      //
      // The case was written when this was believed to be unreachable, on the reasoning that a handle
      // to a value type is refused by `asCDataType::MakeHandle` and the heap allocation therefore
      // never happens. That reasoning is still correct about handles; it was the wrong requirement. The
      // instruction is reached with the optimizer off, by `Differential.ValueConversionExchangeIsTranslated`
      // and by the benchmark's `unoptimized` row, and both compare it against the interpreter. The
      // earlier note here said nothing had ever produced it; that is recorded rather than deleted
      // because the way it was wrong - an "unreachable" finding is a finding about a *configuration* -
      // is the thing worth remembering.
      // The two loads, the two stores, and nothing else: the exchange needs both words resident at
      // once, which is the whole reason it takes two scratch registers rather than one.
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(kScratch2_64, asmjit::x86::qword_ptr(abi_.sp, static_cast<std::int32_t>(kPtrSize)));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch2_64);
      a_.mov(asmjit::x86::qword_ptr(abi_.sp, static_cast<std::int32_t>(kPtrSize)), kScratch64);
      return Outcome::Translated;

    case AngelScript::asBC_PshV4:
      a_.sub(abi_.sp, static_cast<std::int32_t>(kDwordSize));
      if (IsXmmPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMovd, asmjit::x86::dword_ptr(abi_.sp), Promoted(ins.var0())->vec);
      } else if (IsPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::dword_ptr(abi_.sp), VarOp32(ins.var0()));
      } else {
        a_.mov(kScratch32, Var32(ins.var0()));
        a_.mov(asmjit::x86::dword_ptr(abi_.sp), kScratch32);
      }
      return Outcome::Translated;

    case AngelScript::asBC_PshV8:
      a_.sub(abi_.sp, static_cast<std::int32_t>(2 * kDwordSize));
      if (IsXmmPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMovq, asmjit::x86::qword_ptr(abi_.sp), Promoted(ins.var0())->vec);
      } else if (IsPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::qword_ptr(abi_.sp), VarOp64(ins.var0()));
      } else {
        a_.mov(kScratch64, Var64(ins.var0()));
        a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      }
      return Outcome::Translated;

    case AngelScript::asBC_PshC4:
    case AngelScript::asBC_TYPEID:
      a_.sub(abi_.sp, static_cast<std::int32_t>(kDwordSize));
      a_.mov(asmjit::x86::dword_ptr(abi_.sp), ins.dword());
      return Outcome::Translated;

    case AngelScript::asBC_PshC8:
      // Translated, and emitted by nothing: walking every `InstrQW` and `InstrSHORT64` site in
      // as_compiler.cpp finds no producer of this opcode. The nearest thing the compiler does with an
      // eight-byte immediate is `asBC_PshC4` twice, or a load from the constant pool string table,
      // which is why a double literal in the tests arrives as a `PshC4` pair. Answered rather than
      // left open so the next person counting the translated column does not spend the probe again.
      a_.mov(kScratch64, ins.qword());
      a_.sub(abi_.sp, static_cast<std::int32_t>(2 * kDwordSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::Translated;

    case AngelScript::asBC_PshVPtr:
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      if (IsXmmPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMovq, asmjit::x86::qword_ptr(abi_.sp), Promoted(ins.var0())->vec);
      } else if (IsPromoted(ins.var0())) {
        a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::qword_ptr(abi_.sp), VarOp64(ins.var0()));
      } else {
        a_.mov(kScratch64, Var64(ins.var0()));
        a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      }
      return Outcome::Translated;

    case AngelScript::asBC_PSF:
      // Pushes the *address* of the variable, not its contents.
      a_.lea(kScratch64, Var32(ins.var0()));
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::Translated;

    case AngelScript::asBC_ClrVPtr:
      a_.mov(Var64(ins.var0()), 0);
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Globals and constant pool entries
      // ----------------------------------------------------------------------
    case AngelScript::asBC_PGA:
    case AngelScript::asBC_FuncPtr:
    case AngelScript::asBC_OBJTYPE: {
      const auto* slot = AddressSlot(ins.pointer());
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      if (slot != nullptr) {
        a_.mov(asmjit::x86::qword_ptr(abi_.sp), slot->reg);
      } else {
        a_.mov(kScratch64, AddressImm(ins.pointer()));
        a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_PshGPtr: {
      // The contents of the address, not the address - the interpreter's own comment calls this the
      // fused form of PGA followed by RDSPtr.
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot == nullptr)
        a_.mov(kScratch64, AddressImm(ins.pointer()));
      a_.mov(kScratch64, asmjit::x86::qword_ptr(base));
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_PshG4: {
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot == nullptr)
        a_.mov(kScratch64, AddressImm(ins.pointer()));
      a_.mov(kScratch2_32, asmjit::x86::dword_ptr(base));
      a_.sub(abi_.sp, static_cast<std::int32_t>(kDwordSize));
      a_.mov(asmjit::x86::dword_ptr(abi_.sp), kScratch2_32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_SetG4: {
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot == nullptr)
        a_.mov(kScratch64, AddressImm(ins.pointer()));
      a_.mov(asmjit::x86::dword_ptr(base), ins.dwordAfterPointer());
      return Outcome::Translated;
    }

    case AngelScript::asBC_CpyVtoG4: {
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot == nullptr)
        a_.mov(kScratch64, AddressImm(ins.pointer()));
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(asmjit::x86::dword_ptr(base), promoted->reg.r32());
      } else if (promoted != nullptr) {
        a_.emit(asmjit::x86::Inst::kIdMovd, asmjit::x86::dword_ptr(base), promoted->vec);
      } else {
        LoadVarBits32(ins.var0(), kScratch2_64);
        a_.mov(asmjit::x86::dword_ptr(base), kScratch2_32);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_CpyGtoV4: {
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot == nullptr)
        a_.mov(kScratch64, AddressImm(ins.pointer()));
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(promoted->reg.r32(), asmjit::x86::dword_ptr(base));
      } else if (promoted != nullptr) {
        a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, asmjit::x86::dword_ptr(base));
      } else {
        a_.mov(kScratch2_32, asmjit::x86::dword_ptr(base));
        a_.mov(Var32(ins.var0()), kScratch2_32);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_LDG: {
      // Loads the address itself into the value register, without dereferencing it.
      const auto* slot = AddressSlot(ins.pointer());
      if (slot != nullptr) {
        a_.mov(ValueRegister64(), slot->reg);
      } else {
        a_.mov(kScratch64, AddressImm(ins.pointer()));
        a_.mov(ValueRegister64(), kScratch64);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_LDV:
      a_.lea(ValueRegister64(), Var32(ins.var0()));
      return Outcome::Translated;

    case AngelScript::asBC_LdGRdR4: {
      const auto* slot = AddressSlot(ins.pointer());
      const auto base = slot != nullptr ? slot->reg : kScratch64;
      if (slot != nullptr) {
        a_.mov(ValueRegister64(), slot->reg);
      } else {
        a_.mov(kScratch64, AddressImm(ins.pointer()));
        a_.mov(ValueRegister64(), kScratch64);
      }
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(promoted->reg.r32(), asmjit::x86::dword_ptr(base));
      } else if (promoted != nullptr) {
        a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, asmjit::x86::dword_ptr(base));
      } else {
        a_.mov(kScratch2_32, asmjit::x86::dword_ptr(base));
        a_.mov(Var32(ins.var0()), kScratch2_32);
      }
      return Outcome::Translated;
    }

      // ----------------------------------------------------------------------
      // Moves between variables and the value register
      // ----------------------------------------------------------------------
    case AngelScript::asBC_SetV4:
    case AngelScript::asBC_SetV1:
    case AngelScript::asBC_SetV2:
      StoreVarImm32(ins.var0(), ins.dword());
      return Outcome::Translated;

    case AngelScript::asBC_SetV8:
      StoreVarImm64(ins.var0(), ins.qword());
      return Outcome::Translated;

    case AngelScript::asBC_CpyVtoV4:
      if (ins.var0() != ins.var1()) {
        const auto* dst = Promoted(ins.var0());
        const auto* src = Promoted(ins.var1());
        if (dst != nullptr && dst->is_xmm) {
          if (src != nullptr && src->is_xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, dst->vec, src->vec);
          else if (src != nullptr)
            a_.emit(asmjit::x86::Inst::kIdMovd, dst->vec, src->reg.r32());
          else
            a_.emit(asmjit::x86::Inst::kIdMovd, dst->vec, Var32(ins.var1()));
        } else if (src != nullptr && src->is_xmm) {
          if (dst != nullptr)
            a_.emit(asmjit::x86::Inst::kIdMovd, dst->reg.r32(), src->vec);
          else
            a_.emit(asmjit::x86::Inst::kIdMovd, Var32(ins.var0()), src->vec);
        } else if (dst != nullptr || src != nullptr) {
          a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(ins.var0()), VarOp32(ins.var1()));
        } else {
          a_.mov(kScratch32, Var32(ins.var1()));
          a_.mov(Var32(ins.var0()), kScratch32);
        }
      }
      return Outcome::Translated;

    case AngelScript::asBC_CpyVtoV8:
      if (ins.var0() != ins.var1()) {
        const auto* dst = Promoted(ins.var0());
        const auto* src = Promoted(ins.var1());
        if (dst != nullptr && dst->is_xmm) {
          if (src != nullptr && src->is_xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, dst->vec, src->vec);
          else if (src != nullptr)
            a_.emit(asmjit::x86::Inst::kIdMovq, dst->vec, src->reg);
          else
            a_.emit(asmjit::x86::Inst::kIdMovq, dst->vec, Var64(ins.var1()));
        } else if (src != nullptr && src->is_xmm) {
          if (dst != nullptr)
            a_.emit(asmjit::x86::Inst::kIdMovq, dst->reg, src->vec);
          else
            a_.emit(asmjit::x86::Inst::kIdMovq, Var64(ins.var0()), src->vec);
        } else if (dst != nullptr || src != nullptr) {
          a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(ins.var0()), VarOp64(ins.var1()));
        } else {
          a_.mov(kScratch64, Var64(ins.var1()));
          a_.mov(Var64(ins.var0()), kScratch64);
        }
      }
      return Outcome::Translated;

    case AngelScript::asBC_CpyVtoR4:
      LoadVarBits32(ins.var0(), ValueRegister64());
      return Outcome::Translated;

    case AngelScript::asBC_CpyVtoR8:
      LoadVarBits64(ins.var0(), ValueRegister64());
      return Outcome::Translated;

    case AngelScript::asBC_CpyRtoV4:
      StoreVarBits32(ins.var0(), ValueRegister64());
      return Outcome::Translated;

    case AngelScript::asBC_CpyRtoV8:
      StoreVarBits64(ins.var0(), ValueRegister64());
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Boolean tests against zero
      // ----------------------------------------------------------------------
      //
      // These three are the ones where the interpreter is most visibly doing something other than
      // what a hand-written translation would do, and each does something different from the other
      // two, so all three are reproduced rather than unified.
    case AngelScript::asBC_NOT: {
      // Tests only the low *byte*, then clears the rest of the dword. Clearing it matters: the value
      // register would otherwise keep a non-zero bit above the result.
      if (const auto* promoted = Promoted(ins.var0()); promoted != nullptr) {
        if (promoted->is_xmm) {
          a_.movd(kScratch32, promoted->vec);
          a_.test(asmjit::x86::al, asmjit::x86::al);
          a_.sete(asmjit::x86::al);
          a_.movzx(kScratch32, asmjit::x86::al);
          a_.movd(promoted->vec, kScratch32);
        } else {
          a_.test(promoted->reg.r8(), promoted->reg.r8());
          a_.sete(promoted->reg.r8());
          a_.movzx(promoted->reg.r32(), promoted->reg.r8());
        }
        return Outcome::Translated;
      }
      a_.cmp(Var8(ins.var0()), 0);
      a_.sete(asmjit::x86::al);
      a_.movzx(kScratch32, asmjit::x86::al);
      a_.mov(Var32(ins.var0()), kScratch32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_TZ:
      // Tests the low *dword*, then clears all eight bytes of the register.
      a_.test(ValueRegister32(), ValueRegister32());
      a_.sete(asmjit::x86::al);
      a_.movzx(ValueRegister32(), asmjit::x86::al);
      return Outcome::Translated;

    case AngelScript::asBC_TNZ:
      a_.test(ValueRegister32(), ValueRegister32());
      a_.setne(asmjit::x86::al);
      a_.movzx(ValueRegister32(), asmjit::x86::al);
      return Outcome::Translated;

    case AngelScript::asBC_TS:
    case AngelScript::asBC_TNS:
    case AngelScript::asBC_TP:
    case AngelScript::asBC_TNP: {
      a_.test(ValueRegister32(), ValueRegister32());
      switch (ins.opcode()) {
      case AngelScript::asBC_TS:
        a_.setl(asmjit::x86::al);
        break;
      case AngelScript::asBC_TNS:
        a_.setge(asmjit::x86::al);
        break;
      case AngelScript::asBC_TP:
        a_.setg(asmjit::x86::al);
        break;
      default:
        a_.setle(asmjit::x86::al);
        break;
      }
      a_.movzx(ValueRegister32(), asmjit::x86::al);
      return Outcome::Translated;
    }

    case AngelScript::asBC_ClrHi:
      // Clears the three bytes above the low one, leaving the upper half of the register alone -
      // unlike TZ, which clears the whole thing.
      a_.mov(kScratch64, asmjit::Imm(0xFFFFFFFF000000FFull));
      a_.and_(ValueRegister64(), kScratch64);
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Negate, increment, decrement
      // ----------------------------------------------------------------------
    case AngelScript::asBC_NEGi:
      a_.emit(asmjit::x86::Inst::kIdNeg, VarOp32(ins.var0()));
      return Outcome::Translated;

    case AngelScript::asBC_NEGf:
      // A float negation is a flip of the sign bit, which is exact for zero and for NaN - where an
      // arithmetic negation could quiet a signalling NaN or lose the sign of a zero.
      if (IsXmmPromoted(ins.var0())) {
        a_.mov(kScratch32, asmjit::Imm(0x80000000u));
        a_.movd(asmjit::x86::xmm1, kScratch32);
        a_.pxor(Promoted(ins.var0())->vec, asmjit::x86::xmm1);
      } else {
        a_.btc(Var32(ins.var0()), 31);
      }
      return Outcome::Translated;

    case AngelScript::asBC_NEGd:
      if (IsXmmPromoted(ins.var0())) {
        a_.mov(kScratch64, asmjit::Imm(0x8000000000000000ull));
        a_.movq(asmjit::x86::xmm1, kScratch64);
        a_.pxor(Promoted(ins.var0())->vec, asmjit::x86::xmm1);
      } else {
        a_.btc(Var64(ins.var0()), 63);
      }
      return Outcome::Translated;

    case AngelScript::asBC_IncVi:
      a_.emit(asmjit::x86::Inst::kIdAdd, VarOp32(ins.var0()), asmjit::Imm(1));
      return Outcome::Translated;

    case AngelScript::asBC_DecVi:
      a_.emit(asmjit::x86::Inst::kIdSub, VarOp32(ins.var0()), asmjit::Imm(1));
      return Outcome::Translated;

    case AngelScript::asBC_BNOT:
      a_.emit(asmjit::x86::Inst::kIdNot, VarOp32(ins.var0()));
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Bitwise
      // ----------------------------------------------------------------------
    case AngelScript::asBC_BAND:
      EmitBinary32(asmjit::x86::Inst::kIdAnd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BOR:
      EmitBinary32(asmjit::x86::Inst::kIdOr, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BXOR:
      EmitBinary32(asmjit::x86::Inst::kIdXor, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BSLL:
      EmitShift32(asmjit::x86::Inst::kIdShl, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

    case AngelScript::asBC_BSRL:
      // The operand is an unsigned `asDWORD` in the interpreter, so this is a logical shift.
      EmitShift32(asmjit::x86::Inst::kIdShr, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

    case AngelScript::asBC_BSRA:
      EmitShift32(asmjit::x86::Inst::kIdSar, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Integer arithmetic
      // ----------------------------------------------------------------------
    case AngelScript::asBC_ADDi:
      EmitBinary32(asmjit::x86::Inst::kIdAdd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_SUBi:
      EmitBinary32(asmjit::x86::Inst::kIdSub, ins.var0(), ins.var1(), ins.var2(), false);
      return Outcome::Translated;

    case AngelScript::asBC_MULi:
      EmitBinary32(asmjit::x86::Inst::kIdImul, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Division and remainder
      // ----------------------------------------------------------------------
      //
      // The only instructions here whose arithmetic can fail in a way the machine code cannot express.
      // `idiv` on a zero divisor raises a hardware divide error, which on Windows arrives as a
      // structured exception the engine has no handler for - so the condition is tested before the
      // instruction rather than discovered by it, and the exit goes back to the interpreter, which is
      // where the engine's own `TXT_DIVIDE_BY_ZERO` machinery lives.
      //
      // The signed forms carry a second case that the hardware does not report at all. The most
      // negative value divided by -1 has no representable result, and `idiv` signals it only as the
      // same divide error; the interpreter raises a *different* message (`TXT_DIVIDE_OVERFLOW`) for
      // it, so the two conditions have to be told apart here and the guard cannot simply be "divisor
      // is zero". Remainder carries the same two cases because the interpreter checks them for `%`
      // too, even though the hardware computes `INT_MIN % -1` as a perfectly ordinary zero.
      //
      // Both guards are emitted before anything is stored, which is what lets the exit re-run the
      // whole instruction interpreted rather than merely abandon it.
    case AngelScript::asBC_DIVi:
    case AngelScript::asBC_MODi:
    case AngelScript::asBC_DIVi64:
    case AngelScript::asBC_MODi64: {
      const bool wide = ins.opcode() == AngelScript::asBC_DIVi64 || ins.opcode() == AngelScript::asBC_MODi64;
      const bool remainder = ins.opcode() == AngelScript::asBC_MODi || ins.opcode() == AngelScript::asBC_MODi64;

      const asmjit::Operand divisor = wide ? VarOp64(ins.var2()) : VarOp32(ins.var2());
      const asmjit::Operand dividend = wide ? VarOp64(ins.var1()) : VarOp32(ins.var1());

      if (const auto* promoted = Promoted(ins.var2()))
        EmitNullGuard(promoted->reg, out_fault);
      else
        EmitNullGuard(wide ? Var64(ins.var2()) : Var32(ins.var2()), out_fault);

      // -1 is the only divisor with a value it cannot divide, and only one dividend reaches it.
      asmjit::Label divide = a_.new_label();
      a_.emit(asmjit::x86::Inst::kIdCmp, divisor, asmjit::Imm(-1));
      a_.jne(divide);
      if (wide) {
        a_.mov(kScratch2_64, asmjit::Imm(std::numeric_limits<std::int64_t>::min()));
        a_.emit(asmjit::x86::Inst::kIdCmp, dividend, kScratch2_64);
      } else {
        a_.emit(asmjit::x86::Inst::kIdCmp, dividend,
                asmjit::Imm(static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min())));
      }
      a_.je(*out_fault);
      a_.bind(divide);

      if (wide) {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, dividend);
        a_.cqo();
        a_.emit(asmjit::x86::Inst::kIdIdiv, divisor);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(ins.var0()), remainder ? asmjit::x86::rdx : kScratch64);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, dividend);
        a_.cdq();
        a_.emit(asmjit::x86::Inst::kIdIdiv, divisor);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(ins.var0()), remainder ? asmjit::x86::edx : kScratch32);
      }
      return Outcome::TranslatedWithFaultRoute;
    }

    case AngelScript::asBC_DIVu:
    case AngelScript::asBC_MODu:
    case AngelScript::asBC_DIVu64:
    case AngelScript::asBC_MODu64: {
      const bool wide = ins.opcode() == AngelScript::asBC_DIVu64 || ins.opcode() == AngelScript::asBC_MODu64;
      const bool remainder = ins.opcode() == AngelScript::asBC_MODu || ins.opcode() == AngelScript::asBC_MODu64;

      const asmjit::Operand divisor = wide ? VarOp64(ins.var2()) : VarOp32(ins.var2());
      const asmjit::Operand dividend = wide ? VarOp64(ins.var1()) : VarOp32(ins.var1());

      if (const auto* promoted = Promoted(ins.var2()))
        EmitNullGuard(promoted->reg, out_fault);
      else
        EmitNullGuard(wide ? Var64(ins.var2()) : Var32(ins.var2()), out_fault);

      if (wide) {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, dividend);
        a_.xor_(asmjit::x86::edx, asmjit::x86::edx);
        a_.emit(asmjit::x86::Inst::kIdDiv, divisor);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(ins.var0()), remainder ? asmjit::x86::rdx : kScratch64);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, dividend);
        a_.xor_(asmjit::x86::edx, asmjit::x86::edx);
        a_.emit(asmjit::x86::Inst::kIdDiv, divisor);
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(ins.var0()), remainder ? asmjit::x86::edx : kScratch32);
      }
      return Outcome::TranslatedWithFaultRoute;
    }

    case AngelScript::asBC_ADDIi:
      EmitImmediateOp32(asmjit::x86::Inst::kIdAdd, ins.var0(), ins.var1(), ins.integerAfterWords());
      return Outcome::Translated;

    case AngelScript::asBC_SUBIi:
      EmitImmediateOp32(asmjit::x86::Inst::kIdSub, ins.var0(), ins.var1(), ins.integerAfterWords());
      return Outcome::Translated;

    case AngelScript::asBC_MULIi:
      EmitMultiplyImmediate32(ins.var0(), ins.var1(), ins.integerAfterWords());
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Floating point arithmetic
      // ----------------------------------------------------------------------
    case AngelScript::asBC_ADDf:
      EmitFloatBinary32(asmjit::x86::Inst::kIdAddss, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_SUBf:
      EmitFloatBinary32(asmjit::x86::Inst::kIdSubss, ins.var0(), ins.var1(), ins.var2(), false);
      return Outcome::Translated;

    case AngelScript::asBC_MULf:
      EmitFloatBinary32(asmjit::x86::Inst::kIdMulss, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_ADDd:
      EmitFloatBinary64(asmjit::x86::Inst::kIdAddsd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_SUBd:
      EmitFloatBinary64(asmjit::x86::Inst::kIdSubsd, ins.var0(), ins.var1(), ins.var2(), false);
      return Outcome::Translated;

    case AngelScript::asBC_MULd:
      EmitFloatBinary64(asmjit::x86::Inst::kIdMulsd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

      // The floating point divisions and remainders. Only a zero divisor can fail, but "zero" here is
      // a floating point comparison and the test has to be built the way the interpreter's `== 0` is:
      // true for -0.0, false for NaN.
      //
      // That is not what `ucomiss` followed by a branch gives on its own. The unordered result - a NaN
      // on either side - sets ZF as well as PF, so a plain `je` would read a NaN divisor as zero and
      // raise for a division the interpreter performs happily. The parity flag is what separates them,
      // and it has to be tested first because the `je` would otherwise have already taken the branch.
      //
      // The remainder forms have no instruction at all. `fmod` is not something SSE computes - the
      // exact result needs the dividend reduced by a multiple of the divisor over the whole exponent
      // range - so they call the same `fmod` the interpreter calls and get the same answer by
      // construction. That is a real call, so it needs the shadow space the Win64 convention requires
      // the caller to provide: without it the callee writes its first four argument slots over the
      // three registers the prologue parks, and the function returns to a caller whose frame pointer
      // is a floating point remainder.
    case AngelScript::asBC_DIVf:
    case AngelScript::asBC_MODf:
    case AngelScript::asBC_DIVd:
    case AngelScript::asBC_MODd: {
      const bool wide = ins.opcode() == AngelScript::asBC_DIVd || ins.opcode() == AngelScript::asBC_MODd;
      const bool remainder = ins.opcode() == AngelScript::asBC_MODf || ins.opcode() == AngelScript::asBC_MODd;

      const asmjit::Operand divisor = wide ? VarOpF64(ins.var2()) : VarOpF32(ins.var2());
      const asmjit::Operand dividend = wide ? VarOpF64(ins.var1()) : VarOpF32(ins.var1());
      const asmjit::Operand quotient = wide ? VarOpF64(ins.var0()) : VarOpF32(ins.var0());

      *out_fault = a_.new_label();
      asmjit::Label ordered = a_.new_label();
      const bool divisor_xmm = IsXmmPromoted(ins.var2());
      if (divisor_xmm && abi_.constants != nullptr) {
        const auto zero = abi_.constants->Intern(a_, 0, wide ? 8 : 4);
        if (wide)
          a_.emit(asmjit::x86::Inst::kIdUcomisd, divisor, zero);
        else
          a_.emit(asmjit::x86::Inst::kIdUcomiss, divisor, zero);
      } else if (wide) {
        a_.xorpd(asmjit::x86::xmm1, asmjit::x86::xmm1);
        a_.emit(asmjit::x86::Inst::kIdUcomisd, asmjit::x86::xmm1, divisor);
      } else {
        a_.xorps(asmjit::x86::xmm1, asmjit::x86::xmm1);
        a_.emit(asmjit::x86::Inst::kIdUcomiss, asmjit::x86::xmm1, divisor);
      }
      a_.jp(ordered);
      a_.je(*out_fault);
      a_.bind(ordered);

      const bool dst_xmm = IsXmmPromoted(ins.var0());
      const bool dividend_xmm = IsXmmPromoted(ins.var1());
      const auto load_into = [&](const asmjit::x86::Vec& target, const asmjit::Operand& source, bool xmm) {
        if (wide) {
          if (xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, target, source);
          else
            a_.emit(asmjit::x86::Inst::kIdMovsd, target, source);
        } else {
          if (xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, target, source);
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, target, source);
        }
      };
      const auto store_from = [&](const asmjit::Operand& dest, const asmjit::x86::Vec& source, bool xmm) {
        if (wide) {
          if (xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, dest, source);
          else
            a_.emit(asmjit::x86::Inst::kIdMovsd, dest, source);
        } else {
          if (xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, dest, source);
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, dest, source);
        }
      };

      if (remainder) {
        load_into(asmjit::x86::xmm0, dividend, dividend_xmm);
        load_into(asmjit::x86::xmm1, divisor, divisor_xmm);
        const std::uint64_t routine =
            wide ? reinterpret_cast<std::uint64_t>(static_cast<double (*)(double, double)>(&std::fmod))
                 : reinterpret_cast<std::uint64_t>(static_cast<float (*)(float, float)>(&std::fmodf));
        a_.mov(kScratch64, asmjit::Imm(routine));
        a_.call(kScratch64);
        store_from(quotient, asmjit::x86::xmm0, dst_xmm);
      } else if (dst_xmm && ins.var0() == ins.var1()) {
        if (wide)
          a_.emit(asmjit::x86::Inst::kIdDivsd, quotient, divisor);
        else
          a_.emit(asmjit::x86::Inst::kIdDivss, quotient, divisor);
      } else if (dst_xmm && ins.var0() != ins.var2()) {
        load_into(Promoted(ins.var0())->vec, dividend, dividend_xmm);
        if (wide)
          a_.emit(asmjit::x86::Inst::kIdDivsd, quotient, divisor);
        else
          a_.emit(asmjit::x86::Inst::kIdDivss, quotient, divisor);
      } else if (dst_xmm) {
        load_into(asmjit::x86::xmm0, dividend, dividend_xmm);
        if (wide)
          a_.emit(asmjit::x86::Inst::kIdDivsd, asmjit::x86::xmm0, quotient);
        else
          a_.emit(asmjit::x86::Inst::kIdDivss, asmjit::x86::xmm0, quotient);
        store_from(quotient, asmjit::x86::xmm0, true);
      } else {
        load_into(asmjit::x86::xmm0, dividend, dividend_xmm);
        if (wide)
          a_.emit(asmjit::x86::Inst::kIdDivsd, asmjit::x86::xmm0, divisor);
        else
          a_.emit(asmjit::x86::Inst::kIdDivss, asmjit::x86::xmm0, divisor);
        store_from(quotient, asmjit::x86::xmm0, false);
      }
      return Outcome::TranslatedWithFaultRoute;
    }

      // The exponent operations, floating point only.
      //
      // SSE has no instruction for a general power, so these are the CRT's `pow` and `powf` - the same
      // two routines the interpreter's own handlers call. That is the point rather than a shortcut: a
      // hand-written `exp(y * log(x))` would be a different function, differing in the last place for
      // most inputs and disagreeing outright about negative bases, and the whole reason to compile an
      // instruction is to get the same answer sooner.
      //
      // `POWdi` is the one mixed form the compiler emits - a double base with an `int` exponent, which
      // is what `double ** int` produces - and it widens the exponent here rather than in a second
      // call, because `pow` takes two doubles and there is no second routine to call. The compiler
      // never emits the mirror image, `int ** double`, because the instruction is chosen by the right
      // operand's type.
      //
      // The integer exponent forms carry the same public shape and a different failure condition, and
      // they are translated - see the block below this one for how, and for why the rule they have to
      // reproduce is why they call the interpreter's own routine rather than a reimplementation.
      case AngelScript::asBC_POWf:
      case AngelScript::asBC_POWd:
      case AngelScript::asBC_POWdi: {
        const bool wide = ins.opcode() != AngelScript::asBC_POWf;

        if (wide) {
          if (IsXmmPromoted(ins.var1()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, VarOpF64(ins.var1()));
          else
            a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm0, VarOpF64(ins.var1()));
          if (ins.opcode() == AngelScript::asBC_POWdi)
            a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, asmjit::x86::xmm1, VarOp32(ins.var2()));
          else if (IsXmmPromoted(ins.var2()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm1, VarOpF64(ins.var2()));
          else
            a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm1, VarOpF64(ins.var2()));
        } else {
          if (IsXmmPromoted(ins.var1()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, VarOpF32(ins.var1()));
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, VarOpF32(ins.var1()));
          if (IsXmmPromoted(ins.var2()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm1, VarOpF32(ins.var2()));
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm1, VarOpF32(ins.var2()));
        }

        // The routine is chosen by width, and the choice is made here rather than at the call because
        // the two overloads are different types - `pow` and `powf` share no pointer type a conditional
        // could settle on.
        const std::uint64_t routine = wide
                                        ? reinterpret_cast<std::uint64_t>(static_cast<double (*)(double, double)>(&std::pow))
                                        : reinterpret_cast<std::uint64_t>(static_cast<float (*)(float, float)>(&std::powf));

        // The shadow space, for the reason the remainders above give: the callee writes its first four
        // argument slots below the return address whether or not it has four arguments.
        a_.mov(kScratch64, asmjit::Imm(routine));
        a_.call(kScratch64);

        // Before the store, per the fault route's rule. The interpreter stores and then tests, so it
        // is the store that this moves rather than an effect it omits - and on the fault path the
        // interpreter re-runs the instruction and stores the same infinity itself.
        EmitInfinityGuard(wide, out_fault);

        if (wide) {
          if (IsXmmPromoted(ins.var0()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF64(ins.var0()), asmjit::x86::xmm0);
          else
            a_.emit(asmjit::x86::Inst::kIdMovsd, VarOpF64(ins.var0()), asmjit::x86::xmm0);
        } else {
          if (IsXmmPromoted(ins.var0()))
            a_.emit(asmjit::x86::Inst::kIdMovaps, VarOpF32(ins.var0()), asmjit::x86::xmm0);
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(ins.var0()), asmjit::x86::xmm0);
        }
        return Outcome::TranslatedWithFaultRoute;
      }

    // The integer exponent operations.
    //
    // Four opcodes and one shape: two variables in, a routine call, a result out, and a flag that says
    // whether the interpreter would have raised instead. The flag is the whole reason this is a call
    // and not a loop - see the declaration of `as_powi` above for what the rule it reports is and why
    // reproducing it here would be a guess.
    //
    // The overflow case is not handled here at all. It branches to the fault exit, which publishes
    // *this* instruction's offset, so the interpreter re-runs it: it calls the same routine, gets the
    // same flag, stores the zero this translation deliberately does not store, and raises
    // `TXT_POW_OVERFLOW`. That is the same division of labour the floating forms above use for an
    // infinity, and for the same reason - the exception machinery is the interpreter's and there is
    // nothing to gain by having a second copy of it.
    //
    // The order of the two operand loads is fixed by the register the routine's address goes in: rax
    // is loaded last, after rcx, rdx and r8 have been filled from the frame it is about to leave.
    case AngelScript::asBC_POWi:
    case AngelScript::asBC_POWu:
    case AngelScript::asBC_POWi64:
    case AngelScript::asBC_POWu64: {
      const bool wide =
          ins.opcode() == AngelScript::asBC_POWi64 || ins.opcode() == AngelScript::asBC_POWu64;

      std::uint64_t routine = 0;
      switch (ins.opcode()) {
      case AngelScript::asBC_POWi:
        routine = reinterpret_cast<std::uint64_t>(&AngelScript::as_powi);
        break;
      case AngelScript::asBC_POWu:
        routine = reinterpret_cast<std::uint64_t>(&AngelScript::as_powu);
        break;
      case AngelScript::asBC_POWi64:
        routine = reinterpret_cast<std::uint64_t>(&AngelScript::as_powi64);
        break;
      default:
        routine = reinterpret_cast<std::uint64_t>(&AngelScript::as_powu64);
        break;
      }

      // Shadow space, for the reason the floating forms above give.

      // The out-parameter. The interpreter hands this routine an uninitialised stack local; it is
      // zeroed here instead, which is the value every path through the routine leaves behind anyway
      // and the only way to keep the read below defined if a future version stops assigning it.
      a_.mov(asmjit::x86::byte_ptr(asmjit::x86::rsp), 0);
      a_.lea(asmjit::x86::r8, asmjit::x86::byte_ptr(asmjit::x86::rsp));

      if (wide) {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_64, VarOp64(ins.var1()));
        a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::rdx, VarOp64(ins.var2()));
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch2_32, VarOp32(ins.var1()));
        a_.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::edx, VarOp32(ins.var2()));
      }

      a_.mov(kScratch64, asmjit::Imm(routine));
      a_.call(kScratch64);

      // The flag is read before the stack is put back rather than after, because `add rsp` would clear
      // the flags a branch placed behind it depends on.
      a_.movzx(kScratch2_32, asmjit::x86::byte_ptr(asmjit::x86::rsp));

      *out_fault = a_.new_label();
      a_.test(kScratch2_32, kScratch2_32);
      a_.jne(*out_fault);

      // The result is stored only on the path that keeps it. On the fault path the interpreter's
      // re-run does the store, and doing it twice would be harmless here only by accident.
      if (wide)
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp64(ins.var0()), kScratch64);
      else
        a_.emit(asmjit::x86::Inst::kIdMov, VarOp32(ins.var0()), kScratch32);
      return Outcome::TranslatedWithFaultRoute;
    }

    case AngelScript::asBC_ADDIf:
    case AngelScript::asBC_SUBIf:
    case AngelScript::asBC_MULIf: {
      unsigned op = asmjit::x86::Inst::kIdAddss;
      if (ins.opcode() == AngelScript::asBC_SUBIf)
        op = asmjit::x86::Inst::kIdSubss;
      else if (ins.opcode() == AngelScript::asBC_MULIf)
        op = asmjit::x86::Inst::kIdMulss;
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      asmjit::Operand constant;
      if (abi_.constants != nullptr) {
        constant = asmjit::Operand(abi_.constants->Intern(a_, FloatBits(ins.singleAfterWords()), 4));
      } else {
        a_.mov(kScratch32, FloatBits(ins.singleAfterWords()));
        a_.pxor(asmjit::x86::xmm1, asmjit::x86::xmm1);
        a_.movd(asmjit::x86::xmm1, kScratch32);
        constant = asmjit::Operand(asmjit::x86::xmm1);
      }
      if (dst != nullptr && dst->is_xmm) {
        if (ins.var0() != ins.var1()) {
          if (src != nullptr && src->is_xmm)
            a_.emit(asmjit::x86::Inst::kIdMovaps, dst->vec, src->vec);
          else
            a_.emit(asmjit::x86::Inst::kIdMovss, dst->vec, VarOpF32(ins.var1()));
        }
        a_.emit(op, dst->vec, constant);
        return Outcome::Translated;
      }
      if (src != nullptr && src->is_xmm)
        a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm0, src->vec);
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm0, VarOpF32(ins.var1()));
      a_.emit(op, asmjit::x86::xmm0, constant);
      a_.emit(asmjit::x86::Inst::kIdMovss, VarOpF32(ins.var0()), asmjit::x86::xmm0);
      return Outcome::Translated;
    }

      // ----------------------------------------------------------------------
      // Comparisons
      // ----------------------------------------------------------------------
    case AngelScript::asBC_CMPi:
    case AngelScript::asBC_CMPu: {
      const bool is_signed = ins.opcode() == AngelScript::asBC_CMPi;
      const auto lhs = VarOp32(ins.var0());
      const auto rhs = VarOp32(ins.var1());
      if (lhs.is_reg() || rhs.is_reg()) {
        EmitCompareToValueRegister(lhs, rhs, is_signed);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch32, lhs);
        EmitCompareToValueRegister(kScratch32, rhs, is_signed);
      }
      return Outcome::TranslatedWithValueFlags;
    }

    case AngelScript::asBC_CMPIi:
      if (ins.integer() == 0)
        EmitTestToValueRegister(VarOp32(ins.var0()), true);
      else
        EmitCompareToValueRegister(VarOp32(ins.var0()), asmjit::Imm(ins.integer()), true);
      return Outcome::TranslatedWithValueFlags;

    case AngelScript::asBC_CMPIu:
      if (ins.dword() == 0)
        EmitTestToValueRegister(VarOp32(ins.var0()), false);
      else
        EmitCompareToValueRegister(VarOp32(ins.var0()), asmjit::Imm(ins.dword()), false);
      return Outcome::TranslatedWithValueFlags;

    case AngelScript::asBC_CMPf:
      if (IsXmmPromoted(ins.var1()))
        a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm1, VarOpF32(ins.var1()));
      else
        a_.emit(asmjit::x86::Inst::kIdMovss, asmjit::x86::xmm1, VarOpF32(ins.var1()));
      EmitFloatCompareToValueRegister(VarOpF32(ins.var0()), asmjit::x86::xmm1, false, IsXmmPromoted(ins.var0()));
      return Outcome::TranslatedWithValueFlags;

    case AngelScript::asBC_CMPd:
      if (IsXmmPromoted(ins.var1()))
        a_.emit(asmjit::x86::Inst::kIdMovaps, asmjit::x86::xmm1, VarOpF64(ins.var1()));
      else
        a_.emit(asmjit::x86::Inst::kIdMovsd, asmjit::x86::xmm1, VarOpF64(ins.var1()));
      EmitFloatCompareToValueRegister(VarOpF64(ins.var0()), asmjit::x86::xmm1, true, IsXmmPromoted(ins.var0()));
      return Outcome::TranslatedWithValueFlags;

    case AngelScript::asBC_CMPIf: {
      asmjit::Operand constant;
      if (abi_.constants != nullptr) {
        constant = asmjit::Operand(abi_.constants->Intern(a_, FloatBits(ins.single()), 4));
      } else {
        a_.mov(kScratch32, FloatBits(ins.single()));
        a_.pxor(asmjit::x86::xmm1, asmjit::x86::xmm1);
        a_.movd(asmjit::x86::xmm1, kScratch32);
        constant = asmjit::Operand(asmjit::x86::xmm1);
      }
      EmitFloatCompareToValueRegister(VarOpF32(ins.var0()), constant, false, IsXmmPromoted(ins.var0()));
      return Outcome::TranslatedWithValueFlags;
    }

      // ----------------------------------------------------------------------
      // Conversions
      // ----------------------------------------------------------------------
    case AngelScript::asBC_iTOf: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        a_.cvtsi2ss(asmjit::x86::xmm0, Var32(ins.var0()));
        a_.movss(Var32(ins.var0()), asmjit::x86::xmm0);
      } else if (!promoted->is_xmm) {
        a_.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
        a_.cvtsi2ss(asmjit::x86::xmm0, promoted->reg.r32());
        a_.movd(promoted->reg.r32(), asmjit::x86::xmm0);
      } else {
        a_.movd(kScratch32, promoted->vec);
        a_.pxor(promoted->vec, promoted->vec);
        a_.cvtsi2ss(promoted->vec, kScratch32);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_fTOi:
    case AngelScript::asBC_fTOu: {
      // `cvttss2si` truncates toward zero, which is what the interpreter's C cast does.
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        a_.cvttss2si(kScratch32, Var32(ins.var0()));
        a_.mov(Var32(ins.var0()), kScratch32);
      } else if (!promoted->is_xmm) {
        a_.movd(asmjit::x86::xmm0, promoted->reg.r32());
        a_.cvttss2si(promoted->reg.r32(), asmjit::x86::xmm0);
      } else {
        a_.cvttss2si(kScratch32, promoted->vec);
        a_.movd(promoted->vec, kScratch32);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_uTOf: {
      // `cvtsi2ss` is signed, so an unsigned source has to go through a 64-bit register where every
      // 32-bit unsigned value is representable.
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        a_.mov(kScratch32, Var32(ins.var0()));
        a_.cvtsi2ss(asmjit::x86::xmm0, kScratch64);
        a_.movss(Var32(ins.var0()), asmjit::x86::xmm0);
      } else if (!promoted->is_xmm) {
        a_.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
        a_.cvtsi2ss(asmjit::x86::xmm0, promoted->reg);
        a_.movd(promoted->reg.r32(), asmjit::x86::xmm0);
      } else {
        a_.movd(kScratch32, promoted->vec);
        a_.pxor(promoted->vec, promoted->vec);
        a_.cvtsi2ss(promoted->vec, kScratch64);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_sbTOi:
    case AngelScript::asBC_swTOi:
    case AngelScript::asBC_ubTOi:
    case AngelScript::asBC_uwTOi: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        if (ins.opcode() == AngelScript::asBC_sbTOi)
          a_.movsx(kScratch32, Var8(ins.var0()));
        else if (ins.opcode() == AngelScript::asBC_swTOi)
          a_.movsx(kScratch32, Var16(ins.var0()));
        else if (ins.opcode() == AngelScript::asBC_ubTOi)
          a_.movzx(kScratch32, Var8(ins.var0()));
        else
          a_.movzx(kScratch32, Var16(ins.var0()));
        a_.mov(Var32(ins.var0()), kScratch32);
      } else {
        LoadVarBits32(ins.var0(), kScratch64);
        if (ins.opcode() == AngelScript::asBC_sbTOi)
          a_.movsx(kScratch2_32, asmjit::x86::al);
        else if (ins.opcode() == AngelScript::asBC_swTOi)
          a_.movsx(kScratch2_32, asmjit::x86::ax);
        else if (ins.opcode() == AngelScript::asBC_ubTOi)
          a_.movzx(kScratch2_32, asmjit::x86::al);
        else
          a_.movzx(kScratch2_32, asmjit::x86::ax);
        StoreVarBits32(ins.var0(), kScratch2_64);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_iTOb:
    case AngelScript::asBC_iTOw: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        if (ins.opcode() == AngelScript::asBC_iTOb)
          a_.movzx(kScratch32, Var8(ins.var0()));
        else
          a_.movzx(kScratch32, Var16(ins.var0()));
        a_.mov(Var32(ins.var0()), kScratch32);
      } else {
        LoadVarBits32(ins.var0(), kScratch64);
        if (ins.opcode() == AngelScript::asBC_iTOb)
          a_.movzx(kScratch2_32, asmjit::x86::al);
        else
          a_.movzx(kScratch2_32, asmjit::x86::ax);
        StoreVarBits32(ins.var0(), kScratch2_64);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_iTOd: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      const auto convert_into = [&](const asmjit::x86::Vec& target) {
        a_.pxor(target, target);
        if (src != nullptr && !src->is_xmm) {
          a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, target, src->reg.r32());
        } else if (src != nullptr) {
          a_.movd(kScratch32, src->vec);
          a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, target, kScratch32);
        } else {
          a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, target,
                  asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
        }
      };
      if (dst != nullptr && dst->is_xmm) {
        convert_into(dst->vec);
      } else {
        convert_into(asmjit::x86::xmm0);
        if (dst != nullptr)
          a_.movq(dst->reg, asmjit::x86::xmm0);
        else
          a_.movsd(Var64(ins.var0()), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_uTOd: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (src != nullptr && !src->is_xmm)
        a_.mov(kScratch32, src->reg.r32());
      else if (src != nullptr)
        a_.movd(kScratch32, src->vec);
      else
        a_.mov(kScratch32, Var32(ins.var1()));
      if (dst != nullptr && dst->is_xmm) {
        a_.pxor(dst->vec, dst->vec);
        a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, dst->vec, kScratch64);
      } else {
        a_.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
        a_.emit(asmjit::x86::Inst::kIdCvtsi2sd, asmjit::x86::xmm0, kScratch64);
        if (dst != nullptr)
          a_.movq(dst->reg, asmjit::x86::xmm0);
        else
          a_.movsd(Var64(ins.var0()), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_fTOd: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      const auto convert_into = [&](const asmjit::x86::Vec& target) {
        if (src != nullptr && src->is_xmm) {
          if (target != src->vec)
            a_.movaps(target, src->vec);
          a_.emit(asmjit::x86::Inst::kIdCvtss2sd, target, target);
        } else if (src != nullptr) {
          a_.movd(target, src->reg.r32());
          a_.emit(asmjit::x86::Inst::kIdCvtss2sd, target, target);
        } else {
          a_.movss(target, asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
          a_.emit(asmjit::x86::Inst::kIdCvtss2sd, target, target);
        }
      };
      if (dst != nullptr && dst->is_xmm) {
        convert_into(dst->vec);
      } else {
        convert_into(asmjit::x86::xmm0);
        if (dst != nullptr)
          a_.movq(dst->reg, asmjit::x86::xmm0);
        else
          a_.movsd(Var64(ins.var0()), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_dTOi:
    case AngelScript::asBC_dTOu: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (dst != nullptr && !dst->is_xmm) {
        if (src != nullptr && src->is_xmm) {
          a_.emit(asmjit::x86::Inst::kIdCvttsd2si, dst->reg.r32(), src->vec);
        } else if (src != nullptr) {
          a_.movq(asmjit::x86::xmm0, src->reg);
          a_.emit(asmjit::x86::Inst::kIdCvttsd2si, dst->reg.r32(), asmjit::x86::xmm0);
        } else {
          a_.emit(asmjit::x86::Inst::kIdCvttsd2si, dst->reg.r32(),
                  asmjit::x86::qword_ptr(abi_.fp, VarDisp(ins.var1())));
        }
        return Outcome::Translated;
      }
      if (src != nullptr && src->is_xmm) {
        a_.emit(asmjit::x86::Inst::kIdCvttsd2si, kScratch32, src->vec);
      } else if (src != nullptr) {
        a_.movq(asmjit::x86::xmm0, src->reg);
        a_.emit(asmjit::x86::Inst::kIdCvttsd2si, kScratch32, asmjit::x86::xmm0);
      } else {
        a_.emit(asmjit::x86::Inst::kIdCvttsd2si, kScratch32,
                asmjit::x86::qword_ptr(abi_.fp, VarDisp(ins.var1())));
      }
      if (dst != nullptr)
        a_.movd(dst->vec, kScratch32);
      else
        a_.mov(Var32(ins.var0()), kScratch32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_dTOf: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      const auto convert_into = [&](const asmjit::x86::Vec& target) {
        if (src != nullptr && src->is_xmm) {
          if (target != src->vec)
            a_.movaps(target, src->vec);
          a_.emit(asmjit::x86::Inst::kIdCvtsd2ss, target, target);
        } else if (src != nullptr) {
          a_.movq(target, src->reg);
          a_.emit(asmjit::x86::Inst::kIdCvtsd2ss, target, target);
        } else {
          a_.movsd(target, asmjit::x86::qword_ptr(abi_.fp, VarDisp(ins.var1())));
          a_.emit(asmjit::x86::Inst::kIdCvtsd2ss, target, target);
        }
      };
      if (dst != nullptr && dst->is_xmm) {
        convert_into(dst->vec);
      } else {
        convert_into(asmjit::x86::xmm0);
        if (dst != nullptr)
          a_.movd(dst->reg.r32(), asmjit::x86::xmm0);
        else
          a_.movss(Var32(ins.var0()), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_i64TOd: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        a_.cvtsi2sd(asmjit::x86::xmm0, Var64(ins.var0()));
        a_.movsd(Var64(ins.var0()), asmjit::x86::xmm0);
      } else if (!promoted->is_xmm) {
        a_.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
        a_.cvtsi2sd(asmjit::x86::xmm0, promoted->reg);
        a_.movq(promoted->reg, asmjit::x86::xmm0);
      } else {
        LoadVarBits64(ins.var0(), kScratch64);
        a_.cvtsi2sd(asmjit::x86::xmm0, kScratch64);
        StoreFloatBits64(ins.var0(), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_u64TOd: {
      LoadVarBits64(ins.var0(), kScratch64);
      EmitUnsignedInt64ToFloatingPoint(a_, true);
      StoreFloatBits64(ins.var0(), asmjit::x86::xmm0);
      return Outcome::Translated;
    }

    case AngelScript::asBC_dTOi64:
    case AngelScript::asBC_dTOu64: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted == nullptr) {
        a_.cvttsd2si(kScratch64, Var64(ins.var0()));
        a_.mov(Var64(ins.var0()), kScratch64);
      } else if (promoted->is_xmm) {
        a_.cvttsd2si(kScratch64, promoted->vec);
        a_.movq(promoted->vec, kScratch64);
      } else {
        a_.movq(asmjit::x86::xmm0, promoted->reg);
        a_.cvttsd2si(kScratch64, asmjit::x86::xmm0);
        a_.mov(promoted->reg, kScratch64);
      }
      return Outcome::Translated;
    }

      // ----------------------------------------------------------------------
      // 64-bit integer arithmetic
      // ----------------------------------------------------------------------
      //
      // Nothing special is required beyond the operand width: every one of these has the same shape
      // as its 32-bit counterpart. They are worth having because a script that uses `int64` at all
      // tends to use it in a loop, where a single untranslated instruction costs the whole block.
    case AngelScript::asBC_ADDi64:
      EmitBinary64(asmjit::x86::Inst::kIdAdd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_SUBi64:
      EmitBinary64(asmjit::x86::Inst::kIdSub, ins.var0(), ins.var1(), ins.var2(), false);
      return Outcome::Translated;

    case AngelScript::asBC_MULi64:
      EmitBinary64(asmjit::x86::Inst::kIdImul, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BAND64:
      EmitBinary64(asmjit::x86::Inst::kIdAnd, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BOR64:
      EmitBinary64(asmjit::x86::Inst::kIdOr, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BXOR64:
      EmitBinary64(asmjit::x86::Inst::kIdXor, ins.var0(), ins.var1(), ins.var2(), true);
      return Outcome::Translated;

    case AngelScript::asBC_BSLL64:
      EmitShift64(asmjit::x86::Inst::kIdShl, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

    case AngelScript::asBC_BSRL64:
      EmitShift64(asmjit::x86::Inst::kIdShr, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

    case AngelScript::asBC_BSRA64:
      EmitShift64(asmjit::x86::Inst::kIdSar, ins.var0(), ins.var1(), ins.var2());
      return Outcome::Translated;

    case AngelScript::asBC_NEGi64:
      a_.emit(asmjit::x86::Inst::kIdNeg, VarOp64(ins.var0()));
      return Outcome::Translated;

    case AngelScript::asBC_BNOT64:
      a_.emit(asmjit::x86::Inst::kIdNot, VarOp64(ins.var0()));
      return Outcome::Translated;

    case AngelScript::asBC_CMPi64:
    case AngelScript::asBC_CMPu64:
    case AngelScript::asBC_CmpPtr: {
      const bool is_signed = ins.opcode() == AngelScript::asBC_CMPi64;
      const auto lhs = VarOp64(ins.var0());
      const auto rhs = VarOp64(ins.var1());
      if (lhs.is_reg() || rhs.is_reg()) {
        EmitCompareToValueRegister(lhs, rhs, is_signed);
      } else {
        a_.emit(asmjit::x86::Inst::kIdMov, kScratch64, lhs);
        EmitCompareToValueRegister(kScratch64, rhs, is_signed);
      }
      return Outcome::TranslatedWithValueFlags;
    }

      // ----------------------------------------------------------------------
      // 64-bit conversions
      // ----------------------------------------------------------------------
      //
      // Two families with two different shapes, and the difference is not a detail: the ones to and
      // from `float` take their source from var1, and the ones to and from `double` work in place on
      // var0. The bytecode table knows this and so does the interpreter, so mixing them up would read
      // a plausible value out of the wrong slot.
    case AngelScript::asBC_iTOi64: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (dst != nullptr && !dst->is_xmm) {
        if (src != nullptr && !src->is_xmm)
          a_.movsxd(dst->reg, src->reg.r32());
        else if (src != nullptr) {
          a_.movd(kScratch32, src->vec);
          a_.movsxd(dst->reg, kScratch32);
        } else {
          a_.movsxd(dst->reg, asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
        }
        return Outcome::Translated;
      }
      if (src != nullptr && !src->is_xmm)
        a_.movsxd(kScratch64, src->reg.r32());
      else if (src != nullptr) {
        a_.movd(kScratch32, src->vec);
        a_.movsxd(kScratch64, kScratch32);
      } else {
        a_.movsxd(kScratch64, asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
      }
      if (dst != nullptr)
        a_.movq(dst->vec, kScratch64);
      else
        a_.mov(Var64(ins.var0()), kScratch64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_uTOi64: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (dst != nullptr && !dst->is_xmm) {
        if (src != nullptr && !src->is_xmm)
          a_.mov(dst->reg.r32(), src->reg.r32());
        else if (src != nullptr)
          a_.movd(dst->reg.r32(), src->vec);
        else
          a_.mov(dst->reg.r32(), asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
        return Outcome::Translated;
      }
      if (src != nullptr && !src->is_xmm)
        a_.mov(kScratch32, src->reg.r32());
      else if (src != nullptr)
        a_.movd(kScratch32, src->vec);
      else
        a_.mov(kScratch32, asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
      if (dst != nullptr)
        a_.movq(dst->vec, kScratch64);
      else
        a_.mov(Var64(ins.var0()), kScratch64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_i64TOi: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (dst != nullptr && !dst->is_xmm) {
        if (src != nullptr && !src->is_xmm)
          a_.mov(dst->reg.r32(), src->reg.r32());
        else if (src != nullptr)
          a_.movd(dst->reg.r32(), src->vec);
        else
          a_.mov(dst->reg.r32(), asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
        return Outcome::Translated;
      }
      if (src != nullptr && !src->is_xmm)
        a_.mov(kScratch32, src->reg.r32());
      else if (src != nullptr)
        a_.movd(kScratch32, src->vec);
      else
        a_.mov(kScratch32, asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
      if (dst != nullptr)
        a_.movd(dst->vec, kScratch32);
      else
        a_.mov(Var32(ins.var0()), kScratch32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_i64TOf: {
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      const auto convert_into = [&](const asmjit::x86::Vec& target) {
        a_.pxor(target, target);
        if (src != nullptr && !src->is_xmm) {
          a_.emit(asmjit::x86::Inst::kIdCvtsi2ss, target, src->reg);
        } else if (src != nullptr) {
          a_.movq(asmjit::x86::xmm0, src->vec);
          a_.emit(asmjit::x86::Inst::kIdCvtsi2ss, target, asmjit::x86::xmm0);
        } else {
          a_.emit(asmjit::x86::Inst::kIdCvtsi2ss, target,
                  asmjit::x86::qword_ptr(abi_.fp, VarDisp(ins.var1())));
        }
      };
      if (dst != nullptr && dst->is_xmm) {
        convert_into(dst->vec);
      } else {
        convert_into(asmjit::x86::xmm0);
        if (dst != nullptr)
          a_.movd(dst->reg.r32(), asmjit::x86::xmm0);
        else
          a_.movss(Var32(ins.var0()), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_u64TOf: {
      LoadVarBits64(ins.var1(), kScratch64);
      EmitUnsignedInt64ToFloatingPoint(a_, false);
      StoreFloatBits32(ins.var0(), asmjit::x86::xmm0);
      return Outcome::Translated;
    }

    case AngelScript::asBC_fTOi64:
    case AngelScript::asBC_fTOu64: {
      // The interpreter truncates to a signed 64-bit and reinterprets the bits as unsigned, so both
      // forms use the signed conversion.
      const auto* dst = Promoted(ins.var0());
      const auto* src = Promoted(ins.var1());
      if (dst != nullptr && !dst->is_xmm) {
        if (src != nullptr && src->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdCvttss2si, dst->reg, src->vec);
        else if (src != nullptr) {
          a_.movd(asmjit::x86::xmm0, src->reg.r32());
          a_.emit(asmjit::x86::Inst::kIdCvttss2si, dst->reg, asmjit::x86::xmm0);
        } else {
          a_.emit(asmjit::x86::Inst::kIdCvttss2si, dst->reg,
                  asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
        }
        return Outcome::Translated;
      }
      if (src != nullptr && src->is_xmm) {
        a_.emit(asmjit::x86::Inst::kIdCvttss2si, kScratch64, src->vec);
      } else if (src != nullptr) {
        a_.movd(asmjit::x86::xmm0, src->reg.r32());
        a_.emit(asmjit::x86::Inst::kIdCvttss2si, kScratch64, asmjit::x86::xmm0);
      } else {
        a_.emit(asmjit::x86::Inst::kIdCvttss2si, kScratch64,
                asmjit::x86::dword_ptr(abi_.fp, VarDisp(ins.var1())));
      }
      if (dst != nullptr)
        a_.movq(dst->vec, kScratch64);
      else
        a_.mov(Var64(ins.var0()), kScratch64);
      return Outcome::Translated;
    }

      // ----------------------------------------------------------------------
      // Increment and decrement through the value register
      // ----------------------------------------------------------------------
      //
      // The interpreter's `**(T**)&m_regs.valueRegister` - the register holds an address, and the
      // operation happens at that address. Nothing here knows what the address points at, which is
      // the point: these are how a script updates a value it only holds a reference to.
    case AngelScript::asBC_INCi:
    case AngelScript::asBC_DECi:
    case AngelScript::asBC_INCi8:
    case AngelScript::asBC_DECi8:
    case AngelScript::asBC_INCi16:
    case AngelScript::asBC_DECi16:
    case AngelScript::asBC_INCi64:
    case AngelScript::asBC_DECi64: {
      a_.mov(kScratch64, ValueRegister64());

      const bool increment = ins.opcode() == AngelScript::asBC_INCi ||
                             ins.opcode() == AngelScript::asBC_INCi8 ||
                             ins.opcode() == AngelScript::asBC_INCi16 ||
                             ins.opcode() == AngelScript::asBC_INCi64;

      asmjit::x86::Mem target = asmjit::x86::dword_ptr(kScratch64);
      switch (ins.opcode()) {
      case AngelScript::asBC_INCi8:
      case AngelScript::asBC_DECi8:
        target = asmjit::x86::byte_ptr(kScratch64);
        break;
      case AngelScript::asBC_INCi16:
      case AngelScript::asBC_DECi16:
        target = asmjit::x86::word_ptr(kScratch64);
        break;
      case AngelScript::asBC_INCi64:
      case AngelScript::asBC_DECi64:
        target = asmjit::x86::qword_ptr(kScratch64);
        break;
      default:
        break;
      }

      if (increment)
        a_.inc(target);
      else
        a_.dec(target);
      return Outcome::Translated;
    }

    case AngelScript::asBC_INCf:
    case AngelScript::asBC_DECf:
    case AngelScript::asBC_INCd:
    case AngelScript::asBC_DECd: {
      // A floating point increment is an add of one, and there is no instruction for it. The one is
      // built from its bit pattern rather than loaded from a pool, since there is nowhere in the
      // emitted code to keep a constant pool.
      const bool is_double = ins.opcode() == AngelScript::asBC_INCd || ins.opcode() == AngelScript::asBC_DECd;
      const bool increment = ins.opcode() == AngelScript::asBC_INCf || ins.opcode() == AngelScript::asBC_INCd;

      a_.mov(kScratch64, ValueRegister64());
      if (is_double) {
        a_.mov(kScratch2_64, static_cast<std::uint64_t>(0x3FF0000000000000ull)); // 1.0
        a_.movq(asmjit::x86::xmm1, kScratch2_64);
        a_.movsd(asmjit::x86::xmm0, asmjit::x86::qword_ptr(kScratch64));
        if (increment)
          a_.addsd(asmjit::x86::xmm0, asmjit::x86::xmm1);
        else
          a_.subsd(asmjit::x86::xmm0, asmjit::x86::xmm1);
        a_.movsd(asmjit::x86::qword_ptr(kScratch64), asmjit::x86::xmm0);
      } else {
        a_.mov(kScratch2_32, static_cast<std::uint32_t>(0x3F800000u)); // 1.0f
        a_.movd(asmjit::x86::xmm1, kScratch2_32);
        a_.movss(asmjit::x86::xmm0, asmjit::x86::dword_ptr(kScratch64));
        if (increment)
          a_.addss(asmjit::x86::xmm0, asmjit::x86::xmm1);
        else
          a_.subss(asmjit::x86::xmm0, asmjit::x86::xmm1);
        a_.movss(asmjit::x86::dword_ptr(kScratch64), asmjit::x86::xmm0);
      }
      return Outcome::Translated;
    }

    case AngelScript::asBC_VAR:
      // Pushes the signed variable index itself, widened to a pointer - not the variable's contents.
      a_.mov(kScratch64, asmjit::Imm(static_cast<std::int64_t>(ins.var0())));
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Object registers and stack-slot handles
      // ----------------------------------------------------------------------
      //
      // These move handles between a variable, the object register and a slot on the stack. None of
      // them touches a reference count - the interpreter's handlers do not either - so they are pure
      // data movement and translate exactly.
    case AngelScript::asBC_LOADOBJ:
      a_.mov(kScratch64, Var64(ins.var0()));
      a_.mov(asmjit::x86::qword_ptr(abi_.regs, static_cast<std::int32_t>(kOffObjectRegister)), kScratch64);
      a_.mov(Var64(ins.var0()), 0);
      a_.mov(asmjit::x86::qword_ptr(abi_.regs, static_cast<std::int32_t>(kOffObjectType)), 0);
      return Outcome::Translated;

    case AngelScript::asBC_STOREOBJ:
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.regs, static_cast<std::int32_t>(kOffObjectRegister)));
      a_.mov(Var64(ins.var0()), kScratch64);
      a_.mov(asmjit::x86::qword_ptr(abi_.regs, static_cast<std::int32_t>(kOffObjectRegister)), 0);
      return Outcome::Translated;

    case AngelScript::asBC_GETOBJ:
      // The argument names a stack slot holding a variable index; the handle moves out of that
      // variable and into the slot, and the variable is cleared.
      //
      // Both offsets here are counts of `asDWORD`s, not bytes, because both are added to the
      // interpreter's `asDWORD*` stack and frame pointers rather than to byte addresses. Getting that
      // wrong is not a subtle error: it reads a handle from four times further away than intended and
      // then dereferences it, which is why this is caught by a crash rather than by a wrong number.
      //
      // rcx holds the stack slot for the whole sequence, so the index scaling happens in rax and rdx
      // keeps the frame address - reusing rcx for the shift would lose the slot.
      a_.lea(asmjit::x86::rcx, asmjit::x86::ptr(abi_.sp, static_cast<std::int32_t>(ins.word0() * kDwordSize)));
      a_.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rcx));

      a_.shl(asmjit::x86::rax, 2); // dword index to byte offset
      a_.mov(asmjit::x86::rdx, abi_.fp);
      a_.sub(asmjit::x86::rdx, asmjit::x86::rax);

      a_.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rdx));
      a_.mov(asmjit::x86::qword_ptr(asmjit::x86::rcx), asmjit::x86::rax);
      a_.mov(asmjit::x86::qword_ptr(asmjit::x86::rdx), 0);
      return Outcome::Translated;

    case AngelScript::asBC_GETOBJREF:
      a_.lea(asmjit::x86::rcx, asmjit::x86::ptr(abi_.sp, static_cast<std::int32_t>(ins.word0() * kDwordSize)));
      a_.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rcx));

      a_.shl(asmjit::x86::rax, 2);
      a_.mov(asmjit::x86::rdx, abi_.fp);
      a_.sub(asmjit::x86::rdx, asmjit::x86::rax);

      a_.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rdx));
      a_.mov(asmjit::x86::qword_ptr(asmjit::x86::rcx), asmjit::x86::rax);
      return Outcome::Translated;

    case AngelScript::asBC_GETREF:
      // Like GETOBJREF, but the slot is given the *address* of the variable rather than its contents.
      // The interpreter casts the index to a signed int before subtracting, so this sign-extends
      // where GETOBJ does not; the two agree for every index the compiler emits, and matching each
      // exactly costs nothing.
      a_.lea(asmjit::x86::rcx, asmjit::x86::ptr(abi_.sp, static_cast<std::int32_t>(ins.word0() * kDwordSize)));
      a_.movsxd(asmjit::x86::rax, asmjit::x86::dword_ptr(asmjit::x86::rcx));

      a_.shl(asmjit::x86::rax, 2);
      a_.mov(asmjit::x86::rdx, abi_.fp);
      a_.sub(asmjit::x86::rdx, asmjit::x86::rax);

      a_.mov(asmjit::x86::qword_ptr(asmjit::x86::rcx), asmjit::x86::rdx);
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Reads and writes through the pointer in the value register
      // ----------------------------------------------------------------------
      //
      // The counterpart of the increment family: the register holds an address, and a variable is
      // read from or written to it at a width chosen by the opcode.
    case AngelScript::asBC_WRTV1: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(asmjit::x86::byte_ptr(ValueRegister64()), promoted->reg.r8());
        return Outcome::Translated;
      }
      LoadVarBits32(ins.var0(), kScratch2_64);
      a_.mov(asmjit::x86::byte_ptr(ValueRegister64()), asmjit::x86::cl);
      return Outcome::Translated;
    }

    case AngelScript::asBC_WRTV2: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.mov(asmjit::x86::word_ptr(ValueRegister64()), promoted->reg.r16());
        return Outcome::Translated;
      }
      LoadVarBits32(ins.var0(), kScratch2_64);
      a_.mov(asmjit::x86::word_ptr(ValueRegister64()), asmjit::x86::cx);
      return Outcome::Translated;
    }

    case AngelScript::asBC_WRTV4: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovd, asmjit::x86::dword_ptr(ValueRegister64()), promoted->vec);
        else
          a_.mov(asmjit::x86::dword_ptr(ValueRegister64()), promoted->reg.r32());
        return Outcome::Translated;
      }
      LoadVarBits32(ins.var0(), kScratch2_64);
      a_.mov(asmjit::x86::dword_ptr(ValueRegister64()), kScratch2_32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_WRTV8: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovq, asmjit::x86::qword_ptr(ValueRegister64()), promoted->vec);
        else
          a_.mov(asmjit::x86::qword_ptr(ValueRegister64()), promoted->reg);
        return Outcome::Translated;
      }
      LoadVarBits64(ins.var0(), kScratch2_64);
      a_.mov(asmjit::x86::qword_ptr(ValueRegister64()), kScratch2_64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_RDR1: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.movzx(promoted->reg.r32(), asmjit::x86::byte_ptr(ValueRegister64()));
        return Outcome::Translated;
      }
      a_.movzx(kScratch32, asmjit::x86::byte_ptr(ValueRegister64()));
      StoreVarBits32(ins.var0(), kScratch64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_RDR2: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr && !promoted->is_xmm) {
        a_.movzx(promoted->reg.r32(), asmjit::x86::word_ptr(ValueRegister64()));
        return Outcome::Translated;
      }
      a_.movzx(kScratch32, asmjit::x86::word_ptr(ValueRegister64()));
      StoreVarBits32(ins.var0(), kScratch64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_RDR4: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovd, promoted->vec, asmjit::x86::dword_ptr(ValueRegister64()));
        else
          a_.mov(promoted->reg.r32(), asmjit::x86::dword_ptr(ValueRegister64()));
        return Outcome::Translated;
      }
      a_.mov(kScratch32, asmjit::x86::dword_ptr(ValueRegister64()));
      a_.mov(Var32(ins.var0()), kScratch32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_RDR8: {
      const auto* promoted = Promoted(ins.var0());
      if (promoted != nullptr) {
        if (promoted->is_xmm)
          a_.emit(asmjit::x86::Inst::kIdMovq, promoted->vec, asmjit::x86::qword_ptr(ValueRegister64()));
        else
          a_.mov(promoted->reg, asmjit::x86::qword_ptr(ValueRegister64()));
        return Outcome::Translated;
      }
      a_.mov(kScratch64, asmjit::x86::qword_ptr(ValueRegister64()));
      a_.mov(Var64(ins.var0()), kScratch64);
      return Outcome::Translated;
    }

      // ----------------------------------------------------------------------
      // Pointers to a member, computed rather than read from the stack
      // ----------------------------------------------------------------------
      //
      // These three put a *member address* in the value register without touching the stack at all,
      // which is what every `object.member` and every `this.member` in a compiled program goes
      // through. Two of them dereference a variable to find their base and therefore have to check it;
      // the third takes the *address* of a variable, which is always valid, and does not.
      //
      // All three write the value register rather than the stack, so unlike `ADDSi` there is no trace
      // to leave behind on the fault path - the guard is taken before anything is stored, and the
      // interpreter re-running the instruction from scratch finds exactly the frame it left.
    case AngelScript::asBC_LoadThisR: {
      // The base is the `this` pointer, which the calling convention puts in the first slot of the
      // frame - the word at the frame pointer itself, read at pointer width. The offset is a signed
      // *byte* displacement, since it is meant to be added to a pointer rather than scaled like a
      // variable index.
      const bool needs_guard = !this_checked_;
      if (const auto* this_ptr = Promoted(0); this_ptr != nullptr && !this_ptr->is_xmm) {
        if (needs_guard) {
          EmitNullGuard(this_ptr->reg, out_fault);
          this_checked_ = true;
        }
        a_.lea(ValueRegister64(), asmjit::x86::ptr(this_ptr->reg, ins.sword0()));
        return needs_guard ? Outcome::TranslatedWithFaultRoute : Outcome::Translated;
      }
      if (needs_guard) {
        EmitNullGuard(asmjit::x86::qword_ptr(abi_.fp), out_fault);
        this_checked_ = true;
      }
      a_.mov(ValueRegister64(), asmjit::x86::qword_ptr(abi_.fp));
      a_.add(ValueRegister64(), ins.sword0());
      return needs_guard ? Outcome::TranslatedWithFaultRoute : Outcome::Translated;
    }

    case AngelScript::asBC_LoadRObjR:
      // A reference-typed variable below the frame pointer is followed to the object it names, and
      // the member offset is then added to that. The variable is named in `asDWORD`s, so it is scaled
      // the same way every other variable reference is; the member offset is a byte displacement and
      // is not.
      EmitNullGuard(Var64(ins.var0()), out_fault);
      a_.mov(ValueRegister64(), Var64(ins.var0()));
      a_.add(ValueRegister64(), ins.sword1());
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_LoadVObjR:
      // The value form of the above: the base is the variable's own address rather than a pointer
      // read out of it. There is nothing to check, because a frame slot is never null - and checking
      // one would be checking the frame pointer, which the prologue has already proved usable.
      a_.lea(ValueRegister64(), asmjit::x86::qword_ptr(abi_.fp, VarDisp(ins.var0()) + ins.sword1()));
      return Outcome::Translated;

      // ----------------------------------------------------------------------
      // Pointer dereferences that have to be able to fail
      // ----------------------------------------------------------------------
      //
      // The engine reports a null dereference as a script exception rather than letting the machine
      // fault, so every one of these tests its pointer and hands the instruction back when the test
      // fails. All seven raise the same message, and the guard is the same shape in all seven - which
      // is why it is one helper rather than seven transcriptions of it.
    case AngelScript::asBC_CHKREF:
      // The pointer on the top of the stack.
      EmitNullGuard(asmjit::x86::qword_ptr(abi_.sp), out_fault);
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_RDSPtr:
      // The same, and then the pointer is followed. `RDSPtr` is where a null actually becomes
      // reachable - the stack slot holds the address of a reference, so a null there is a null
      // variable rather than a null value - and it is this instruction the interpreter blames.
      EmitNullGuard(asmjit::x86::qword_ptr(abi_.sp), out_fault);
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(kScratch64, asmjit::x86::qword_ptr(kScratch64));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_ADDSi:
      // An offset added to the pointer on the stack, in place. The offset is signed: a *negative* one
      // walks backwards from the pointer, which is how the compiler reaches a base subobject, and
      // reading the argument as unsigned would turn that into a four-gigabyte jump.
      EmitNullGuard(asmjit::x86::qword_ptr(abi_.sp), out_fault);
      a_.add(asmjit::x86::qword_ptr(abi_.sp), ins.sword0());
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_ChkNullV:
      // A variable holding a pointer, rather than a pointer on the stack. Read at pointer width - the
      // interpreter casts the slot to `asDWORD**` and dereferences that, which is a pointer's worth of
      // bytes no matter what `asDWORD` names.
      EmitNullGuard(Var64(ins.var0()), out_fault);
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_ChkNullS:
      // A stack *slot*, named as an offset in `asDWORD`s from the stack pointer. The scaling is the
      // part to get right: the interpreter's `l_sp` is an `asDWORD*`, so `l_sp + word0` is four bytes
      // per word, and taking the argument as a byte offset reads somewhere far above the slot the
      // engine meant.
      //
      // Reached by nothing, though unlike `PshC8` above the compiler *does* still emit it: its one
      // site is as_compiler.cpp:2412, inside `MoveArgsToStack`'s branch for a reference parameter of
      // object type, guarded by `args[n]->type.dataType.IsObjectHandle()`. The guard is the reason it
      // never fires - by the time that line runs the argument's handle has already been converted
      // away, so `IsObjectHandle()` is false and the branch is not taken. Six argument shapes that
      // ought to reach it (a handle passed to a `const T &in`, a temporary, a function's result, a
      // null handle, a member, an array element) all compile to `GETOBJREF`/`GETOBJ` followed by
      // `asBC_ChkRefS`, which is the case below and has two tests of its own. So the guard the shape
      // actually gets is the one two cases down, and this case is here for completeness.
      EmitNullGuard(asmjit::x86::qword_ptr(abi_.sp, static_cast<std::int32_t>(ins.word0() * kDwordSize)), out_fault);
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_ChkRefS:
      // Two dereferences, not one: the stack holds a *handle*, and it is the object the handle names
      // that must not be null. A null handle is not checked here, because the interpreter does not
      // check it either - it dereferences the handle to reach the object and would fault on a null one
      // just as compiled code does. Reproducing the check the interpreter makes means reproducing the
      // one it does not make as well, or the two disagree about which programs crash.
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(kScratch64, asmjit::x86::qword_ptr(kScratch64));
      EmitNullGuard(kScratch64, out_fault);
      return Outcome::TranslatedWithFaultRoute;

    case AngelScript::asBC_AllocMem: {
      // The initialization-list buffer: one allocation, zeroed, stored straight into a local.
      //
      // The interpreter's handler is `*var = asNEWARRAY(asBYTE, size); memset(*var, 0, size);`
      // (as_context.cpp:4602), and the allocation is why this is a call rather than a `malloc`: the
      // buffer is freed later by `asBC_FREE`, which reaches `asCScriptEngine::CallFree` and that is
      // `userFree` - the same global pair `asNEWARRAY` allocates from (`as_memory.h:77`,
      // `as_scriptengine.cpp:4985`). Allocating from a different heap would produce a buffer the
      // interpreter's free would then hand to the wrong deallocator.
      //
      // Those two globals are reached through `asAllocMem`, which the SDK publishes and which
      // as_memory.cpp defines as exactly the `asNEWARRAY` expression above (as_memory.cpp:171). So
      // this is not a reimplementation of the interpreter's allocator; it is the interpreter's
      // allocator, under its public name.
      //
      // `asBC_FREE` stays interpreted, and that is not a gap: the buffer is only freed once, at scope
      // exit, and by the time it is, the object type is the only thing that knows what is in it.
      const auto size = static_cast<std::int32_t>(ins.dword());

      // Shadow space for both calls at once - neither has more than one argument, and allocating it
      // once keeps the stack balanced on the one path out of here.

      a_.mov(kScratch2_32, size);
      a_.mov(kScratch64, asmjit::Imm(reinterpret_cast<std::uint64_t>(&AngelScript::asAllocMem)));
      a_.call(kScratch64);

      // Stored before the zeroing call, which needs the pointer in rcx and is about to use rax for its
      // own address. The interpreter stores first as well, and for a reason that does not apply here -
      // but the order costs nothing and is the one the handler reads in.
      a_.mov(Var64(ins.sword0()), kScratch64);
      if (size >= 0 && size <= 256) {
        // Small literal buffers are common; zero them inline with SSE2 instead of calling memset.
        a_.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
        std::int32_t offset = 0;
        for (; offset + 16 <= size; offset += 16)
          a_.movdqu(asmjit::x86::xmmword_ptr(kScratch64, offset), asmjit::x86::xmm0);
        if (size - offset >= 8) {
          a_.mov(asmjit::x86::qword_ptr(kScratch64, offset), 0);
          offset += 8;
        }
        if (size - offset >= 4) {
          a_.mov(asmjit::x86::dword_ptr(kScratch64, offset), 0);
          offset += 4;
        }
        if (size - offset >= 2) {
          a_.mov(asmjit::x86::word_ptr(kScratch64, offset), 0);
          offset += 2;
        }
        if (size - offset >= 1)
          a_.mov(asmjit::x86::byte_ptr(kScratch64, offset), 0);
      } else {
        a_.mov(kScratch2_64, kScratch64);
        a_.mov(asmjit::x86::r8d, size);
        a_.xor_(asmjit::x86::edx, asmjit::x86::edx);
        a_.mov(kScratch64, asmjit::Imm(reinterpret_cast<std::uint64_t>(static_cast<void* (*)(void*, int, std::size_t)>(&std::memset))));
        a_.call(kScratch64);
      }

      return Outcome::Translated;
    }

    // ----------------------------------------------------------------------
    // The rest of the initialisation-list family
    // ----------------------------------------------------------------------
    //
    // `AllocMem` above is the first of four instructions that together build an array or dictionary
    // literal, and the other three are here. The four touch the engine not at all: they allocate a
    // buffer, write its header and store its elements, all through pointers the script already owns.
    // Nothing about them needs an object type's behaviour table or an address to call, which is the
    // test that separates them from `ALLOC` and `FREE` below - those two are refused, and these three
    // were refused only for having been written down as one group.
    //
    // The SDK's JIT guide names the group and expects all four, under "Initialization list
    // management": "Allocates the memory for the initialization list buffer / asBC_AllocMem", "Sets
    // the number of elements that will be repeated afterwards / asBC_SetListSize", "Sets the type of
    // the next element / asBC_SetListType", "Pushes the address of the list element on the stack /
    // asBC_PshListElmnt". So this is not an invention of the emitter's - the four are one of the
    // sections the documentation groups instructions by, and three of them were in the refusal column
    // because they had never been written rather than because anything stood in the way.
    //
    // Which is the reason they are worth stating as a group rather than three separate cases: the
    // boundary this emitter draws is "does the instruction need a private class layout", not "how
    // exotic is the instruction", and a literal is not exotic. It is what `int[] a = {1, 2, 3};`
    // compiles to.
    case AngelScript::asBC_SetListSize:
    case AngelScript::asBC_SetListType: {
      // Two opcodes, one instruction. The interpreter's handlers are the same three statements with
      // different names on them - write an `asUINT` at `var + off` (as_context.cpp:4622 and :4651) -
      // and the only thing that distinguishes a count from a type id is which header field the offset
      // points at. Two cases here would be two copies of one store, free to drift apart.
      //
      // `off` is a byte displacement into the buffer (`*(asUINT*)(var+off)`) while `sword0` names the
      // *local holding the buffer pointer*, in `asDWORD`s below the frame pointer like every other
      // variable. Two different scales, in the same instruction.
      //
      // The two names are reached by different literals, which is worth knowing before deciding one of
      // them is untested: `SetListSize` is in every list pattern and a typed `array` literal produces
      // it, while `SetListType` records a *runtime* element type and is emitted only for the `?` of a
      // pattern whose type is deduced from the value (as_compiler.cpp:4143, and :4269 for a null
      // handle). A `dictionary literal`, whose registered pattern is `{repeat {string, ?}}`, is what
      // produces that; `array<int>` never does.
      //
      // No null guard, because the interpreter has none: its `asASSERT(var)` at both sites is compiled
      // out in Release and the store faults in both arms alike. A guard here would make compiled code
      // raise a script exception where interpreted code segfaults, which is a difference in what the
      // two *do* rather than in how fast they do it - and `EmitNullGuard` would not even help, since
      // the hand-back re-runs this same instruction in the interpreter and faults there instead.
      a_.mov(kScratch64, Var64(ins.sword0()));
      a_.mov(kScratch2_32, ins.dwordAfterDword());
      a_.mov(asmjit::x86::dword_ptr(kScratch64, static_cast<std::int32_t>(ins.dword())), kScratch2_32);
      return Outcome::Translated;
    }

    case AngelScript::asBC_PshListElmnt:
      // The address of one element, pushed: `var + off` rather than the value there, so this is the
      // `PSF` plus `ADDSi` pair the compiler emits for a member access, fused into one instruction
      // (as_context.cpp:4636). The pointer is what the element's own constructor or assignment reads
      // and writes through, so the addition is what the instruction is for - storing the buffer
      // pointer alone would hand every element the same address.
      //
      // `off` is again a byte displacement and `sword0` again names the local, so the same two scales
      // as the case above.
      a_.mov(kScratch64, Var64(ins.sword0()));
      a_.add(kScratch64, static_cast<std::int32_t>(ins.dword()));
      a_.sub(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::Translated;

    case AngelScript::asBC_COPY: {
      // Pops a destination pointer, then copies the block the source pointer names onto it and leaves
      // the destination in its place. Both pointers can be null and both are checked before anything
      // moves - the two checks are the only place in the emitter where one instruction guards twice,
      // and they branch to one exit rather than two. See `EmitNullGuard` for what the second one
      // overwriting the first used to do here, which is nothing at all.
      //
      // Unlike the interpreter, nothing is popped until after the check. The interpreter pops first
      // and then raises with the stack already advanced; that is correct for it, because it never runs
      // the instruction again, but this exit *does* - the interpreter takes over at the instruction
      // and runs it from the start. Handing it a stack it has already half-popped would pop a second
      // time and leave the frame pointer four bytes short of where the unwinder expects it.
      const auto size_in_bytes = static_cast<std::int64_t>(ins.word0()) * static_cast<std::int64_t>(kDwordSize);

      const auto destination = asmjit::x86::qword_ptr(abi_.sp);
      const auto source = asmjit::x86::qword_ptr(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(kScratch64, destination); // the destination, kept in rax until it is stored back below
      a_.mov(asmjit::x86::rdx, source);
      EmitNullGuard(kScratch64, out_fault);
      EmitNullGuard(asmjit::x86::rdx, out_fault);

      if (size_in_bytes <= kInlineCopyBytes) {
        // Straight-line moves. The count is a compile-time constant here, so the loop that a copy
        // routine would run is unrolled instead of executed, and the whole thing costs two
        // instructions per eight bytes rather than the ~20 cycles a `rep movsb` spends starting up.
        // See `kInlineCopyBytes` for where the line between the two is drawn.
        //
        // The tail is four bytes and never narrower, which is not an approximation: the instruction
        // carries its count in *dwords* - the interpreter's handler reads it with `asBC_WORDARG0` and
        // multiplies by four - so the byte count is a multiple of four by construction. There is no
        // object of five, six or seven bytes that could reach this, and a two-byte step written to
        // handle one would be a branch nothing can ever take.
        //
        // Nothing is rounded up to an eight-byte multiple either. A read past the end of the object
        // could take a page fault the interpreter would not take, and a write past it would corrupt
        // whatever sits next in the frame, so the widths are exact rather than convenient.
        const auto copy8 = [&](std::int32_t offset) {
          a_.mov(kScratch2_64, asmjit::x86::qword_ptr(asmjit::x86::rdx, offset));
          a_.mov(asmjit::x86::qword_ptr(kScratch64, offset), kScratch2_64);
        };
        const auto copy4 = [&](std::int32_t offset) {
          a_.mov(kScratch2_32, asmjit::x86::dword_ptr(asmjit::x86::rdx, offset));
          a_.mov(asmjit::x86::dword_ptr(kScratch64, offset), kScratch2_32);
        };
        const auto copy16 = [&](std::int32_t offset) {
          a_.movdqu(asmjit::x86::xmm0, asmjit::x86::xmmword_ptr(asmjit::x86::rdx, offset));
          a_.movdqu(asmjit::x86::xmmword_ptr(kScratch64, offset), asmjit::x86::xmm0);
        };

        std::int64_t offset = 0;
        for (; size_in_bytes - offset >= 16; offset += 16)
          copy16(static_cast<std::int32_t>(offset));
        const auto remainder = size_in_bytes - offset;
        if (remainder >= 8) {
          copy8(static_cast<std::int32_t>(offset));
          offset += 8;
        }
        if (size_in_bytes - offset >= 4)
          copy4(static_cast<std::int32_t>(offset));
      } else {
        // Large copy: an SSE2 16-byte loop with a scalar tail, so it needs no string registers and
        // leaves rdi/rsi free for variable promotion.
        const std::int64_t chunks = size_in_bytes / 16;
        const std::int64_t tail = size_in_bytes % 16;
        a_.mov(asmjit::x86::r8, kScratch64);
        if (chunks > 0) {
          a_.mov(kScratch2_64, asmjit::Imm(chunks));
          asmjit::Label loop = a_.new_label();
          a_.bind(loop);
          a_.movdqu(asmjit::x86::xmm0, asmjit::x86::xmmword_ptr(asmjit::x86::rdx));
          a_.movdqu(asmjit::x86::xmmword_ptr(asmjit::x86::r8), asmjit::x86::xmm0);
          a_.add(asmjit::x86::rdx, 16);
          a_.add(asmjit::x86::r8, 16);
          a_.dec(kScratch2_64);
          a_.jnz(loop);
        }
        std::int64_t tail_offset = 0;
        if (tail >= 8) {
          a_.mov(kScratch2_64, asmjit::x86::qword_ptr(asmjit::x86::rdx));
          a_.mov(asmjit::x86::qword_ptr(asmjit::x86::r8), kScratch2_64);
          tail_offset += 8;
        }
        if (tail - tail_offset >= 4) {
          a_.mov(kScratch2_32, asmjit::x86::dword_ptr(asmjit::x86::rdx, static_cast<std::int32_t>(tail_offset)));
          a_.mov(asmjit::x86::dword_ptr(asmjit::x86::r8, static_cast<std::int32_t>(tail_offset)), kScratch2_32);
          tail_offset += 4;
        }
        if (tail - tail_offset >= 2) {
          a_.movzx(kScratch2_32, asmjit::x86::word_ptr(asmjit::x86::rdx, static_cast<std::int32_t>(tail_offset)));
          a_.mov(asmjit::x86::word_ptr(asmjit::x86::r8, static_cast<std::int32_t>(tail_offset)), asmjit::x86::cx);
          tail_offset += 2;
        }
        if (tail - tail_offset >= 1) {
          a_.movzx(kScratch2_32, asmjit::x86::byte_ptr(asmjit::x86::rdx, static_cast<std::int32_t>(tail_offset)));
          a_.mov(asmjit::x86::byte_ptr(asmjit::x86::r8, static_cast<std::int32_t>(tail_offset)), asmjit::x86::cl);
        }
      }

      a_.add(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(asmjit::x86::qword_ptr(abi_.sp), kScratch64);
      return Outcome::TranslatedWithFaultRoute;
    }

      // ----------------------------------------------------------------------
      // Reference copies that do not touch a reference count
      // ----------------------------------------------------------------------
      //
      // `REFCPY` and `RefCpyV` are the two opcodes that assign an object handle, and the interpreter's
      // handler for each is the same body (as_context.cpp:3276 and :4553), which reduces to one pointer
      // store unless the type is counted:
      //
      //     if( !(objType->flags & (asOBJ_NOCOUNT | asOBJ_VALUE)) ) {
      //         if( *d != 0 && beh->release ) m_engine->CallObjectMethod(*d, beh->release);
      //         if( s != 0 && beh->addref )   m_engine->CallObjectMethod(s, beh->addref);
      //     }
      //     *d = s;
      //
      // That condition is decidable here, at compile time, and decidable *exactly* rather than
      // approximately: the object type is not looked up through the engine, it is carried in the
      // instruction. The handler reads it as `(asCObjectType*)asBC_PTRARG(l_bc)`, which is
      // `ins.pointer()` below - a pointer baked into the bytecode when the script was compiled, and
      // stable for as long as the module that owns it.
      //
      // What makes that pointer usable without an internal header is the SDK's own inheritance chain:
      // `asCObjectType : public asCTypeInfo : public asITypeInfo` (as_objecttype.h:101,
      // as_typeinfo.h:63, angelscript.h:1069). Single inheritance at every step, so the base subobject
      // is at offset zero, and a pointer to the object type is simultaneously a valid `asITypeInfo*` -
      // which is precisely how the engine itself hands these out. `GetFlags()` is a public pure virtual
      // on `asITypeInfo` (angelscript.h:1087), so the flags are read through the vtable: no private
      // access, no internal type named, and no layout assumed beyond the one guarantee C++ makes about
      // single inheritance.
      //
      // The counted half is not here. `beh->addref` and `beh->release` are members of `asCObjectType`
      // reached through a layout that `GetFlags()` deliberately does not expose, so this case takes
      // only the types where the store *is* the assignment, and a counted one is translated in the
      // function compiler instead, by calling the engine's own `AddRefScriptObject` and
      // `ReleaseScriptObject` - the same two routines the interpreter's handler calls, in its order.
      // `runtime.cpp` has that reasoning; what matters here is that the split is drawn by the type and
      // not by the two code paths, so both arms ask the same question of the same data and there is no
      // type the two can disagree about.
      //
      // The public interface was checked for a way to do it *in this shape* rather than assumed to
      // lack one, since the pointer is already in hand and only the addresses are missing.
      // `asITypeInfo` does reach the behaviours - `GetBehaviourByIndex(n, &outBehaviour)`
      // (angelscript.h:1117) - but it returns an `asIScriptFunction*`, which has no callable address
      // in it, so a translation built on it would have to re-enter the VM per handle assignment: a
      // cost above the interpreted instruction it would be replacing. The engine's exported routines
      // are what make it cheap, and they take a type and a pointer rather than a behaviour, which is
      // why the counted half lives where it does.
    case AngelScript::asBC_REFCPY: {
      if (!IsRefcountFreeObjectType(ins.pointer()))
        return Outcome::Unsupported;

      // The destination is popped and the source read from *below* it, which is the order the handler
      // uses and not an arbitrary choice: `s` is read from the stack after the pop, so reading it from
      // the old top would take the destination pointer as the object to be assigned.
      //
      // No fault route. The instruction can still fault - a stale `d` is a write to an address the
      // script should not own - but the interpreter's own handler has already committed to the same
      // write by then, so there is no state to protect by handing back, and the store is the last thing
      // the handler does.
      a_.mov(kScratch64, asmjit::x86::qword_ptr(abi_.sp));
      a_.add(abi_.sp, static_cast<std::int32_t>(kPtrSize));
      a_.mov(kScratch2_64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(asmjit::x86::qword_ptr(kScratch64), kScratch2_64);
      return Outcome::Translated;
    }

    case AngelScript::asBC_RefCpyV: {
      if (!IsRefcountFreeObjectType(ins.pointer()))
        return Outcome::Unsupported;

      // Same assignment, and the two differences from the above are both in the handler: the
      // destination is a named local rather than a pointer off the stack - this is "assign to v", not
      // "assign and leave a result" - and the source is read without being popped, because the
      // surrounding expression still owns that slot.
      //
      // The destination is the *address* of the variable, since `d` is a `void**` and the store goes
      // through it; `lea` rather than a load is what makes the difference, and a `mov` here would
      // write the handle over the variable's own address in memory.
      a_.lea(kScratch64, asmjit::x86::ptr(abi_.fp, VarDisp(ins.sword0())));
      a_.mov(kScratch2_64, asmjit::x86::qword_ptr(abi_.sp));
      a_.mov(asmjit::x86::qword_ptr(kScratch64), kScratch2_64);
      return Outcome::Translated;
    }

    default:
      // Everything else is left exactly as it is. The block ends here and the interpreter runs this
      // instruction and everything after it until the next entry point.
      //
      // **The call family used to be refused here, and the reason written down for it was wrong.**
      // That version said a translated `asBC_CALL` could not invoke its callee "even if every private
      // symbol were declared", because the only handle a JIT is given - the public `asIScriptFunction`
      // - publishes no callable address, and because the entry points that do take arguments of types
      // this target has no definition of. Both halves of that were true and the conclusion did not
      // follow from them, which is worth recording rather than quietly deleting, because the reasoning
      // reads as sound right up to the last step.
      //
      // The address is not needed. A callee is reached the way the interpreter reaches it - by id,
      // through the engine's own table - and the absence of a callable address in `asIScriptFunction`
      // is not an oversight to be worked around: a JIT that held one would be holding a pointer the
      // engine cannot invalidate when the module goes away. And the internal types do not have to be
      // *defined* to be *named*: a declaration is enough to form a call, and a declaration that
      // disagrees with the definition stops matching the exported symbol's mangled name and fails the
      // link. That is a checked failure. The failure this file's header comment names - a class layout
      // reproduced by hand and drifting out of step - is a silent one, and the two are not the same
      // risk. `runtime.cpp` is built on that distinction, and the three declarations at the top of it
      // are the whole of the dependency.
      //
      // So the calls are translated, in the function compiler rather than here - and they do not all
      // have the same shape, which is worth stating because this paragraph used to say they did.
      // `asBC_CALL` and `asBC_CALLINTF` end their block with a bare epilogue and nothing published,
      // because after them the registers describe the *callee*. `asBC_CALLSYS` does not: a registered
      // function is entered and left like any other routine, and the block carries on across the call
      // with the published stack pointer reloaded. The reason is the one given above - a native call
      // needs no frame of its own, so nothing about the registers changes except the stack pointer the
      // marshaller advanced - and the consequence is the whole shape of a compiled menu script: a run of
      // native code punctuated by calls rather than a block per call. That distinction is not academic.
      // The benchmark suite was designed on the assumption that "every call ends the block", which is
      // what this paragraph said, and its `generic_calls` row was written expecting to lose and came out
      // at 1.61x on 92.5% coverage instead. See the CALL and CALLSYS cases in `function_compiler.cpp`
      // for what each translation removes, and `runtime.cpp` for the entry points they reach.
      //
      // `asBC_RET` is the guide's second clause - "the instructions that setup a call to a new script
      // function, or that return from a previous instruction" - and it is off by default, but not for
      // the reason the clause gives. What the clause names is the *frame*, and the frame was never the
      // obstacle: the engine's own `asCContext::PopCallState` pops it, reached the way the other
      // internal entry points are. It was translated on exactly that basis, verified against the
      // interpreter, and then turned off on measurement - the predicate that says whether a frame may
      // be popped is a call into the engine that serialises two pointers, and paying it on every
      // return made the call-heavy rows of the benchmark twenty to forty-five percent slower, with
      // nothing gained anywhere past the control's own spread. The RET case in `function_compiler.cpp`
      // is the record: the table, the method, and the cheaper predicates that were tried and are each
      // wrong on their own.
      //
      // It is in the list below rather than in the paragraph above for that reason alone, and the
      // distinction is worth keeping straight - the calls above are translated because the guide's
      // advice turned out not to apply to them, and this one is off because it applies and the
      // translation is not worth having anyway. The first was a reasoning error; this is a judgement
      // with numbers behind it.
      //
      // And off rather than absent, which is the distinction the `Options` comment in `asjit.hpp`
      // draws: the case in `function_compiler.cpp` is written and compiled into this library, behind
      // `Options::translate_returns`, and the differential suite runs it. What is below is the default
      // configuration, and this instruction is one of exactly two that a default decision is made
      // about rather than a translation.
      //
      // What is left is the residue, and each entry below is refused on its own grounds. The
      // distinction that matters is between an instruction that *cannot* be translated without taking
      // on a risk this component has decided not to take, and one that could be but is not worth it -
      // the second is a judgement, and a judgement is only honest if it is written down as one.
      //
      // `asBC_ALLOC`'s script-object branch used to be refused here, on the judgement that a few
      // dispatches per object ever created were not worth the argument rewriting and the cleanup tail
      // the translation would have to get exactly right. Half of that was a judgement and the other
      // half was a miscount: the benchmark suite's sixteen sites are construction paths, but a
      // construction path is a loop body as soon as the script constructs in one, and the
      // argument-slot rewrite the translation looked hardest to reproduce turned out to be the
      // engine's own answer rather than this component's to derive - `GetSpaceNeededForArguments` is
      // the interpreter's computation of where the slot sits. So it is translated, in
      // `function_compiler.cpp`, with the allocation and the pre-initialisation reached through
      // `CallAlloc` and `ScriptObject_Construct` - declarations of the same kind as the ones
      // `runtime.cpp` already makes. See the ALLOC case there and `runtime::AllocateScriptObject`.
      //
      // `asBC_ALLOC`'s *value*-type branch was refused next, and that paragraph was wrong in both of
      // its two halves - which is worth recording, because the two errors are different mistakes and
      // only one of them was a judgement.
      //
      // The first was the tail. It allocates, pushes the object pointer, calls the constructor as a
      // system function (as_context.cpp:3167), pops a variable address, and then, if `doProcessSuspend`
      // is set, asks two questions: whether `asCContext::m_doSuspend` says a suspension is pending, in
      // which case it stops; and, failing that, whether the constructor raised, in which case it hands
      // the fresh memory back to the allocator and nulls the variable. The refusal treated the pair as
      // inseparable because the first question has no accessor. It is not the pair that matters - it
      // is which answer is unavailable. A suspension the translation fails to take is a *delay*: the
      // VM takes it at the next point it checks for one, which is the margin `bail_if_suspend` already
      // takes at every call. An exception the translation fails to notice is a leak and a variable
      // pointing at memory the allocator has already been given back. Only one of those is
      // irrecoverable, and it is the one that is published: `asIScriptContext::GetState` returns
      // `m_status`, which is the whole of the second question. The refusal refused the instruction
      // over the half it could answer.
      //
      // The second was reachability, and it was asserted rather than measured. The claim was that the
      // branch could not be reached from a script at all - that `IsVariableOnHeap` restricts it to
      // module globals, reference members and generated factory stubs, none of which is a function the
      // JIT is offered. That is true of the two it names and false as a description of the branch: a
      // **value type passed by value is constructed on the heap at the call site**, so an ordinary
      // `Take(Vec3(1.0f, 2.0f, 3.0f))` walks one and a value type forwarded through two calls walks
      // two. The probe that established this took one test and four minutes, and the paragraph it
      // replaced had been sitting in this list for three sessions. A claim about what no script
      // produces is a claim a script can settle.
      //
      // So it is translated, in `function_compiler.cpp`, with the allocation reached through
      // `CallAlloc`, the constructor called through the same `CallSystemFunction` the `asBC_CALLSYS`
      // translation uses, and the exception tail written out against `GetState`. See the ALLOC case
      // there and `runtime::ConstructValueObject`.
      //
      // `asBC_Thiscall1` is off by default, and it is the one entry in this list whose default rests on
      // reachability rather than on cost. The cost is real and was measured, but it is the second
      // reason and not the first, and the first is the one that cannot be answered with a faster
      // machine.
      //
      // The instruction exists to be fast, and what makes it fast is the routine behind it. The
      // compiler emits it for exactly one shape (as_compiler.cpp:17433) - a method on an object type
      // returning a reference and taking one four-byte integer - and the handler at
      // `as_context.cpp:4800` is written to that assumption rather than checking it: it does
      // everything itself, with its own null check, its own two stack pops, and its own call through
      // `asCScriptEngine::CallObjectMethodRetPtr` (as_context.cpp:4844). That routine is the one call
      // routine in the engine that takes no context, which is possible because a one-pointer method
      // call needs no marshalling, and that absence is the whole of the saving.
      //
      // So the obvious translation is to reach the same routine, and it was written and it works: the
      // call is made, the reference lands in the value register, and the benchmark's call-heavy rows do
      // not move. It is also wrong, in a way no benchmark can see, because the interpreter pairs that
      // call with one line the routine does not need and the *script* does. `m_callingSystemFunction` is
      // set to the callee before the call and cleared after it (as_context.cpp:4835 and :4853), and
      // `asCContext::SetException` - the only way a native function can raise - opens with
      // `if (m_callingSystemFunction == 0) return asERROR;` (as_context.cpp:4985), raising nothing.
      // Nothing else on that path can set the field: it has no public accessor, the writer that restores
      // it is gated on `AS_EXECUTION_DESERIALIZATION`, and the general `CallSystemFunction` sets and
      // clears it internally for its own calls (as_callfunc.cpp:790 and :821; the generic branch at
      // as_context.cpp:5869). A translation that calls `CallObjectMethodRetPtr` from outside the
      // interpreter therefore runs methods whose failures are silently dropped.
      //
      // That is a wrong script result rather than a crash, and the differential suite states it exactly.
      // `Fault::Get(int)` has the one signature the compiler picks this instruction for, and raises when
      // handed a negative argument. Interpreted, the script stops at the call with
      // `asEXECUTION_EXCEPTION` and the string "fault: method called with a negative argument"; compiled
      // through the fast path, the same script reports `asEXECUTION_FINISHED`, an empty exception string,
      // and runs on past the call to print the value the raise was supposed to prevent - `11\n` against
      // `11\n9\n999\n`. A second test does worse than diverge: `Differential.TryCatchCatchingAnException
      // FromANative` faults under the fast path, because a `try` around such a call expects the
      // exception machinery to have run. `Differential.AThiscall1ShapedMethodThatRaisesAgreesWithThe
      // Interpreter` is the test that pins this, and it is green with the instruction handed back.
      //
      // The general path has no such problem, and that was established rather than assumed: it sets and
      // clears `m_callingSystemFunction` itself, so a method reached through it raises exactly as it does
      // from the interpreter, and it reproduces the rest of the fast path - the same null check and the
      // same `TXT_NULL_POINTER_ACCESS` exception, the same published stack pointer left on the object
      // pointer for the exception handler (as_callfunc.cpp:735), and the reference written to the same
      // value register in the tail branch that names references (as_callfunc.cpp:889). With this case
      // translating against `CallSystemFunction` the suite is green - and that is no longer a past
      // tense about an experiment: the case is in `function_compiler.cpp` behind
      // `Options::translate_object_method_calls`, and the test that pins the raise above runs under
      // both configurations, so both halves of this paragraph are asserted rather than described.
      //
      // Which leaves the general path as the only faithful route, and prices it, because it is exactly
      // the trade the instruction exists not to make: the marshaller, for a call that needs no
      // marshalling. The benchmark was asked, both arms built and run with the *interpreted* column as
      // the control, since nothing done to this instruction can touch it:
      //
      //   row                    interp control   translated   refused
      //   arith_int                        0.98x       8.66x     8.88x
      //   array_index                      1.01x       0.80x     1.79x
      //   cast_heavy                       1.00x       1.04x     1.04x
      //
      // `array_index` is the only row in the suite that reaches the instruction - four sites, all
      // inside that row's loop - and it is the whole of the result: 81.4 ms compiled with the case
      // translating against 36.1 ms with it refused, a 2.26x slowdown of the compiled arm, or 1.79x
      // speedup turned into 0.80x. The same row's interpreted arm moved by 0.9% between the two runs,
      // and the two rows that do not reach the instruction moved by under 1%, which is what makes that
      // ratio the instruction's cost rather than the machine's. Coverage of the row *rose* while its
      // ratio fell - 81.6% against 87.2% - which is the useful shape of the result: translating more is
      // not the same as running faster, and this is the row where the two disagree.
      //
      // The suite now takes that measurement rather than quoting it. The `fullcov` benchmark variant is
      // this configuration, the rows that could reach either instruction opt into it, and running one
      // gives the pair of rows directly - `array_index` at 1.38x and 81.7% against 0.62x and 92.7% in
      // the run this paragraph was last checked against, which is the same result with the same shape.
      // A future engine version that moved it would move a row rather than require this argument to be
      // made again.
      //
      // One caveat, because it applies to every table this component has recorded. The interpreted
      // column is stable *within* a pair of runs and not across them: `arith_int`'s interpreted time has
      // been anywhere between 321 ms and 462 ms over these five runs while that same row's compiled time
      // stayed inside 53.1 ± 1.6 ms. So the control is what makes a pair readable, the raw compiled
      // times are the part of a table to trust on its own, and a ratio quoted across two runs that were
      // not taken together means nothing.
      //
      // The two grounds decide different things, which is why both are written down. Correctness decides
      // *which* route is available at all, and it is not a measurement - the fast path is not slower
      // here, it is unfaithful, so no amount of tuning reaches it. Cost then decides whether the one
      // available route is worth taking, and what would overturn that is a cheaper general path - a
      // `CallSystemFunction` that skipped the marshaller for one-pointer calls, which is the fast path
      // itself - and not a better translation of this instruction, since the translation is already the
      // best available route to the engine's own call.
      //
      // `asBC_CallPtr` was refused here for the layout reason and is no longer, which is worth the
      // sentence because the refusal read as final. The dispatch is on the callee's *kind* -
      // `func->funcType`, four cases with their own stack handling (as_context.cpp:4301) - and that
      // field does belong to the function object. But the question it answers is published:
      // `asIScriptFunction::GetFuncType` reports the same value, and the delegate accessors beside it
      // publish the two fields that case reads. So the dispatch is translated against the published
      // interface, and the two kinds the interface cannot reach - an unbound variable and an imported
      // function - are handed back to the interpreter rather than handled, which is what the
      // translation's false return is for. See the CallPtr case in `function_compiler.cpp` and
      // `runtime::EnterFunctionPointer`.
      //
      // `asBC_Cast` was refused here for the layout reason in its strongest form: "there is nothing in
      // it that is not layout", four reads out of two classes this target has no definitions for. That
      // was false, and it was false in the way a wrong reason is worse than no reason - it read as
      // settled. Every one of the four is published, and the instruction is translated in the function
      // compiler beside the object lifetime operations, which is where a reference-counting
      // instruction belongs. The paragraph that used to stand here is worth one sentence rather than
      // nothing, because the mistake in it was not the reachability: the handler reads
      // `asCScriptObject::objType` and calls `obj->AddRef()`, both of which really are out of reach,
      // and the conclusion drawn was that there was no route at all rather than no *direct* route.
      //
      // It has since been measured, which the rest of the refusals in this list have not been and the
      // reason it is worth the two sentences. `cast_heavy` is the row written for it - a loop that casts
      // to an interface the object's dynamic type implements and to a sibling type it does not, so both
      // outcomes and the reference each one takes or does not take are in the loop body - and the two
      // arms differ only in whether this case translates:
      //
      //   row                    interp control   translated   refused
      //   cast_heavy                       1.00x       1.04x     1.03x
      //
      // A 1% gain on a row that is 76% translated against 71%, and the interpreted arm of the row moved
      // by 0.7% between the two runs. So the translation is roughly free rather than profitable, and it
      // is kept: the instruction is on the path of every handle cast a script makes, the alternative to
      // translating it is a hand-back at the cast, and 1% is what the measurement says the hand-back is
      // worth. It is written down because "roughly free" is a number here rather than an impression,
      // and because the row that measures it is the one to re-run if this case ever changes.
      //
      // `asBC_STR` is not refused so much as absent: its handler is `asASSERT(false)` followed by a
      // skip of its own argument (as_context.cpp:2972), under a "TODO: NEWSTRING: Deprecate this
      // instruction". The interpreter aborts on it. Falling through to here reproduces that exactly,
      // and a case would mean choosing a behaviour the engine does not have.
      //
      // `asBC_CALLBND` is the one refusal here that would be a translation if the engine published one
      // more thing. Its handler resolves an import index to the function bound to it and then calls it
      // by exactly the routes this component already has - `CallScriptFunction` for a script target,
      // `CallSystemFunction` for a registered one, and both are already reached from
      // `function_compiler.cpp`'s `asBC_CALL`. What
      // is missing is the resolution: `m_engine->importedFunctions[i & ~FUNC_IMPORTED]->boundFunctionId`
      // is the interpreter's whole answer, and `importedFunctions` is private with no accessor. The
      // published pair that looks like it would do - `asIScriptFunction::GetId` into
      // `asIScriptEngine::GetFunctionById` - does not, because the id in the bytecode is an *import*
      // index tagged with `FUNC_IMPORTED` and `GetFunctionById` takes a function id. Two things would
      // have to change to close it, and the second is why it is not worth pursuing: the importing
      // module would also have to exist. `asBC_CALLBND` is emitted only for a call to a function the
      // module declared `import` (as_compiler.cpp:17425), and the menu builds one module per script and
      // never calls `BindImportedFunction`, so it has no import to reach.
      //
      // asBC_SUSPEND is not here only because the function compiler intercepts it before this point:
      // ending the block is what the suspend test does, so it cannot be an instruction translation.
      return Outcome::Unsupported;
    }
  }

} // namespace base::asjit
