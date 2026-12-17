//
// Created by X-ray on 13/09/2026.
//

#include "function_compiler.hpp"

#include <asmjit/core/error_handler.h>
#include <asmjit/x86.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "abi.hpp"
#include "bytecode.hpp"
#include "bytecode_optimizer.hpp"
#include "bytecode_transformer.hpp"

#include "emitter.hpp"
#include "runtime.hpp"
#include "script_object_layout.hpp"

// The engine's internal headers are allowed now: the call translator reads the system-function
// interface and parameter types to emit the host call itself, and the return path reads the context's
// calling-function field. They are PRIVATE to this target via vendor/angelscript.cmake.
#include <as_config.h>
#include <as_callfunc.h>
#include <as_context.h>
#include <as_datatype.h>
#include <as_objecttype.h>
#include <as_scriptengine.h>
#include <as_scriptfunction.h>

namespace AngelScript {
  int CallSystemFunction(int id, asCContext* context);
} // namespace AngelScript

namespace base::asjit {
  namespace {

    // Sentinel for "this block was reached by a branch rather than by a JitEntry". Only the blocks
    // carrying a real entry offset are ever published; the rest exist so that a branch whose target
    // lies inside the compiled region can stay native instead of returning to the interpreter.
    constexpr std::uint32_t kNoJitEntry = 0xFFFFFFFFu;

    // Sentinel for "no block is emitted after this one", so a block that ends the function can never be
    // mistaken for one with a block to fall into.
    constexpr std::uint32_t kNoFallThrough = 0xFFFFFFFFu;

    struct Block {
      std::uint32_t offset = 0;
      bool loop_header = false;
      asmjit::Label label;
      asmjit::Label label_fast;
      asmjit::Label dispatch;

      // Every asBC_JitEntry whose successor is this block. The common case is one, kept inline to
      // avoid a heap allocation per block during module build.
      std::uint32_t first_jit_entry = kNoJitEntry;
      std::vector<std::uint32_t> extra_jit_entries;

      // Whether this block translated at least one instruction. A block that did not is emitted as a
      // bare exit, so that a branch into it still works, but it is never published - handing the VM a
      // block that translates nothing would cost a call and a return to achieve what the null
      // argument already does for free.
      bool emitted = false;
    };

    // asmjit reports problems by calling out to one of these rather than by returning every error
    // through the call chain, so the handler is where the failure is noticed. Only the first counts:
    // a failed emission is usually followed by more of them.
    class ErrorCollector final : public asmjit::ErrorHandler {
    public:
      void handle_error(asmjit::Error err, const char* message, asmjit::BaseEmitter*) override {
        if (error_ == asmjit::kErrorOk) {
          error_ = err;
          message_ = message != nullptr ? message : "";
        }
      }

      [[nodiscard]] bool ok() const noexcept { return error_ == asmjit::kErrorOk; }

      asmjit::Error error_ = asmjit::kErrorOk;
      std::string message_;
    };

    // The relation a conditional branch asks about. What it is asked *of* is the caller's business:
    // the branch wants to know whether that value is below zero, equal to it, or above it, and whether
    // it reads the answer out of memory or out of the flags is a difference in how the answer is
    // reached rather than in what the answer is.
    enum class BranchRelation { Equal, NotEqual, Negative, NotNegative, Positive, NotPositive };

    // The relation `opcode` asks about, for the eight opcodes IsConditionalBranch accepts. The two
    // low-width tests ask the same question as the full-width pair they are named after, and differ
    // only in how much of the value register they read.
    //
    // Which the name does not always give away: asBC_JP and asBC_JNP are the two halves of a signed
    // comparison against zero, not the parity flag their names would otherwise imply.
    [[nodiscard]] BranchRelation RelationTestedBy(AngelScript::asEBCInstr opcode) noexcept {
      switch (opcode) {
      case AngelScript::asBC_JZ:
      case AngelScript::asBC_JLowZ:
        return BranchRelation::Equal;
      case AngelScript::asBC_JNZ:
      case AngelScript::asBC_JLowNZ:
        return BranchRelation::NotEqual;
      case AngelScript::asBC_JS:
        return BranchRelation::Negative;
      case AngelScript::asBC_JNS:
        return BranchRelation::NotNegative;
      case AngelScript::asBC_JP:
        return BranchRelation::Positive;
      case AngelScript::asBC_JNP:
        return BranchRelation::NotPositive;
      default:
        // Never reached: the caller has asked IsConditionalBranch first. The alternative to answering
        // is an emit function that walks away without emitting, which is a branch that does not branch
        // - the one outcome here that is worse than the wrong one.
        return BranchRelation::Equal;
      }
    }

    // The relation each conditional branch actually tests, then the branch itself.
    //
    // Written as a signed comparison rather than as the flag test each relation reads most directly
    // (`js` for Negative, say), because both sources are correct under that reading and only one of
    // them is correct under the other. The register form compares the value register against zero, so
    // the subtraction it performs cannot overflow and its sign flag is its result's sign. The flag
    // form's flags are the ones left by the materialisation's own `sub`, whose operands are the two
    // `setcc` results - 0 and 1 - so that subtraction cannot overflow either, for the same reason and
    // by the same argument.
    //
    // That is the whole of why `jl` is right here, and it is invisible from both call sites: a
    // materialisation that subtracted anything other than a pair of 0/1 values would make these four
    // wrong by the overflow flag while the register form stayed right, and every test that does not
    // produce an overflowed comparison would still pass.
    void EmitRelation(asmjit::x86::Assembler& a, BranchRelation relation, const asmjit::Label& taken) {
      switch (relation) {
      case BranchRelation::Equal:
        a.je(taken);
        return;
      case BranchRelation::NotEqual:
        a.jne(taken);
        return;
      case BranchRelation::Negative:
        a.jl(taken);
        return;
      case BranchRelation::NotNegative:
        a.jge(taken);
        return;
      case BranchRelation::Positive:
        a.jg(taken);
        return;
      case BranchRelation::NotPositive:
        a.jle(taken);
        return;
      }
    }

    // Where a conditional branch reads the value it tests.
    enum class BranchSource {
      // Out of the value register: load it and compare it against zero, which is what the
      // interpreter's handler for every one of these does. This is the form that needs no assumption
      // at all - the register is in memory and its contents are whatever the program last put there,
      // which is the same thing the interpreter would be reading.
      ValueRegister,

      // Out of the flags, where the instruction emitted immediately before this branch is one that
      // reported `Emitter::Outcome::TranslatedWithValueFlags`. That outcome is a promise that the
      // flags describe the value register's contents, which is exactly the comparison this branch would
      // otherwise have done for itself - so the branch is the same test with a load and a compare
      // removed from it.
      //
      // The adjacency is the whole of the correctness argument and it is not a property of the
      // bytecode: it is a property of the two emissions above being consecutive in the code this
      // function is writing. Hence the caller's rule that this is used only for a branch in the same
      // block as the comparison it follows - a block boundary is a place another translation unit, or
      // the interpreter, can arrive at with flags of its own.
      //
      // The byte-wide pair is where the two forms are not literally the same test: the register form
      // asks whether the low *byte* is zero and the flag form asks it of the whole dword. They answer
      // the same because the low byte of -1, of 0 and of 1 is zero exactly when the value is - which is
      // a fact about what the comparisons produce, not about bytes, and is the second reason this source
      // is only ever chosen after one of them.
      Flags,
    };

    // Which value-register operands an instruction reads or overwrites. Anything not named as
    // touching the register is treated as reading it, so an instruction that is added later cannot
    // silently make the liveness analysis claim a value is dead when it is not.
    struct ValueRegisterAccess {
      bool reads = true;
      bool writes = false;
    };

    [[nodiscard]] ValueRegisterAccess ValueRegisterAccessOf(AngelScript::asEBCInstr opcode) noexcept {
      switch (opcode) {
      case AngelScript::asBC_JitEntry:
      case AngelScript::asBC_PopPtr:
      case AngelScript::asBC_PshNull:
      case AngelScript::asBC_SwapPtr:
      case AngelScript::asBC_PshV4:
      case AngelScript::asBC_PshV8:
      case AngelScript::asBC_PshC4:
      case AngelScript::asBC_TYPEID:
      case AngelScript::asBC_PshC8:
      case AngelScript::asBC_PshVPtr:
      case AngelScript::asBC_PSF:
      case AngelScript::asBC_ClrVPtr:
      case AngelScript::asBC_PGA:
      case AngelScript::asBC_FuncPtr:
      case AngelScript::asBC_OBJTYPE:
      case AngelScript::asBC_PshGPtr:
      case AngelScript::asBC_PshG4:
      case AngelScript::asBC_SetG4:
      case AngelScript::asBC_CpyVtoG4:
      case AngelScript::asBC_CpyGtoV4:
      case AngelScript::asBC_SetV4:
      case AngelScript::asBC_SetV1:
      case AngelScript::asBC_SetV2:
      case AngelScript::asBC_SetV8:
      case AngelScript::asBC_CpyVtoV4:
      case AngelScript::asBC_CpyVtoV8:
      case AngelScript::asBC_NOT:
      case AngelScript::asBC_NEGi:
      case AngelScript::asBC_NEGf:
      case AngelScript::asBC_NEGd:
      case AngelScript::asBC_IncVi:
      case AngelScript::asBC_DecVi:
      case AngelScript::asBC_BNOT:
      case AngelScript::asBC_BAND:
      case AngelScript::asBC_BOR:
      case AngelScript::asBC_BXOR:
      case AngelScript::asBC_BSLL:
      case AngelScript::asBC_BSRL:
      case AngelScript::asBC_BSRA:
      case AngelScript::asBC_ADDi:
      case AngelScript::asBC_SUBi:
      case AngelScript::asBC_MULi:
      case AngelScript::asBC_DIVi:
      case AngelScript::asBC_MODi:
      case AngelScript::asBC_DIVi64:
      case AngelScript::asBC_MODi64:
      case AngelScript::asBC_DIVu:
      case AngelScript::asBC_MODu:
      case AngelScript::asBC_DIVu64:
      case AngelScript::asBC_MODu64:
      case AngelScript::asBC_ADDIi:
      case AngelScript::asBC_SUBIi:
      case AngelScript::asBC_MULIi:
      case AngelScript::asBC_ADDIf:
      case AngelScript::asBC_SUBIf:
      case AngelScript::asBC_MULIf:
      case AngelScript::asBC_ADDf:
      case AngelScript::asBC_SUBf:
      case AngelScript::asBC_MULf:
      case AngelScript::asBC_ADDd:
      case AngelScript::asBC_SUBd:
      case AngelScript::asBC_MULd:
      case AngelScript::asBC_DIVf:
      case AngelScript::asBC_MODf:
      case AngelScript::asBC_DIVd:
      case AngelScript::asBC_MODd:
      case AngelScript::asBC_POWf:
      case AngelScript::asBC_POWd:
      case AngelScript::asBC_POWdi:
      case AngelScript::asBC_POWi:
      case AngelScript::asBC_POWu:
      case AngelScript::asBC_POWi64:
      case AngelScript::asBC_POWu64:
      case AngelScript::asBC_iTOf:
      case AngelScript::asBC_fTOi:
      case AngelScript::asBC_uTOf:
      case AngelScript::asBC_fTOu:
      case AngelScript::asBC_sbTOi:
      case AngelScript::asBC_swTOi:
      case AngelScript::asBC_ubTOi:
      case AngelScript::asBC_uwTOi:
      case AngelScript::asBC_iTOb:
      case AngelScript::asBC_iTOw:
      case AngelScript::asBC_iTOd:
      case AngelScript::asBC_uTOd:
      case AngelScript::asBC_fTOd:
      case AngelScript::asBC_dTOi:
      case AngelScript::asBC_dTOu:
      case AngelScript::asBC_dTOf:
      case AngelScript::asBC_ADDi64:
      case AngelScript::asBC_SUBi64:
      case AngelScript::asBC_MULi64:
      case AngelScript::asBC_BAND64:
      case AngelScript::asBC_BOR64:
      case AngelScript::asBC_BXOR64:
      case AngelScript::asBC_BSLL64:
      case AngelScript::asBC_BSRL64:
      case AngelScript::asBC_BSRA64:
      case AngelScript::asBC_NEGi64:
      case AngelScript::asBC_BNOT64:
      case AngelScript::asBC_iTOi64:
      case AngelScript::asBC_uTOi64:
      case AngelScript::asBC_i64TOi:
      case AngelScript::asBC_i64TOf:
      case AngelScript::asBC_u64TOf:
      case AngelScript::asBC_fTOi64:
      case AngelScript::asBC_fTOu64:
      case AngelScript::asBC_i64TOd:
      case AngelScript::asBC_u64TOd:
      case AngelScript::asBC_dTOi64:
      case AngelScript::asBC_dTOu64:
      case AngelScript::asBC_VAR:
      case AngelScript::asBC_LOADOBJ:
      case AngelScript::asBC_STOREOBJ:
      case AngelScript::asBC_GETOBJ:
      case AngelScript::asBC_GETOBJREF:
      case AngelScript::asBC_GETREF:
      case AngelScript::asBC_REFCPY:
      case AngelScript::asBC_RefCpyV:
      case AngelScript::asBC_Cast:
      case AngelScript::asBC_FREE:
      case AngelScript::asBC_CHKREF:
      case AngelScript::asBC_RDSPtr:
      case AngelScript::asBC_ADDSi:
      case AngelScript::asBC_ChkNullV:
      case AngelScript::asBC_ChkNullS:
      case AngelScript::asBC_ChkRefS:
      case AngelScript::asBC_AllocMem:
      case AngelScript::asBC_SetListSize:
      case AngelScript::asBC_SetListType:
      case AngelScript::asBC_PshListElmnt:
      case AngelScript::asBC_COPY:
      case AngelScript::asBC_SUSPEND:
      case AngelScript::asBC_JMP:
        return {false, false};

      case AngelScript::asBC_PopRPtr:
      case AngelScript::asBC_LDG:
      case AngelScript::asBC_LDV:
      case AngelScript::asBC_LdGRdR4:
      case AngelScript::asBC_CpyVtoR4:
      case AngelScript::asBC_CpyVtoR8:
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu:
      case AngelScript::asBC_CMPIi:
      case AngelScript::asBC_CMPIu:
      case AngelScript::asBC_CMPf:
      case AngelScript::asBC_CMPd:
      case AngelScript::asBC_CMPIf:
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr:
      case AngelScript::asBC_LoadThisR:
      case AngelScript::asBC_LoadRObjR:
      case AngelScript::asBC_LoadVObjR:
      case AngelScript::asBC_CALL:
      case AngelScript::asBC_CALLINTF:
      case AngelScript::asBC_CALLSYS:
      case AngelScript::asBC_CallPtr:
      case AngelScript::asBC_ALLOC:
      case AngelScript::asBC_Thiscall1:
        return {false, true};

      case AngelScript::asBC_TZ:
      case AngelScript::asBC_TNZ:
      case AngelScript::asBC_TS:
      case AngelScript::asBC_TNS:
      case AngelScript::asBC_TP:
      case AngelScript::asBC_TNP:
      case AngelScript::asBC_ClrHi:
      case AngelScript::asBC_CpyRtoV4:
      case AngelScript::asBC_CpyRtoV8:
      case AngelScript::asBC_PshRPtr:
      case AngelScript::asBC_INCi:
      case AngelScript::asBC_DECi:
      case AngelScript::asBC_INCi8:
      case AngelScript::asBC_DECi8:
      case AngelScript::asBC_INCi16:
      case AngelScript::asBC_DECi16:
      case AngelScript::asBC_INCi64:
      case AngelScript::asBC_DECi64:
      case AngelScript::asBC_INCf:
      case AngelScript::asBC_DECf:
      case AngelScript::asBC_INCd:
      case AngelScript::asBC_DECd:
      case AngelScript::asBC_WRTV1:
      case AngelScript::asBC_WRTV2:
      case AngelScript::asBC_WRTV4:
      case AngelScript::asBC_WRTV8:
      case AngelScript::asBC_RDR1:
      case AngelScript::asBC_RDR2:
      case AngelScript::asBC_RDR4:
      case AngelScript::asBC_RDR8:
      case AngelScript::asBC_RET:
        return {true, true};

      default:
        return {true, false};
      }
    }

    struct LivenessResult {
      bool ok = false;
      // 0 = dead, 1 = live, 2 = not an instruction start (conservatively live).
      std::vector<std::uint8_t> live_in;
    };

    // Backward liveness for the value register alone, enough to tell whether a comparison's result
    // survives the conditional branch that consumes it.
    void AnalyzeValueRegisterLiveness(const ByteCode* blob, std::uint32_t length, LivenessResult& result) {
      result.ok = false;
      result.live_in.clear();

      struct Node {
        std::uint32_t offset;
        std::uint32_t size;
        AngelScript::asEBCInstr opcode;
      };

      thread_local std::vector<Node> nodes;
      nodes.clear();
      nodes.reserve(32);
      for (std::uint32_t pc = 0; pc < length;) {
        const Instruction ins(blob + pc);
        const auto size = ins.size();
        if (size == 0 || pc + size > length)
          return;
        if (ins.opcode() == AngelScript::asBC_JMPP)
          return;
        nodes.push_back({pc, static_cast<std::uint32_t>(size), ins.opcode()});
        pc += static_cast<std::uint32_t>(size);
      }
      if (nodes.empty()) {
        result.ok = true;
        return;
      }

      thread_local std::vector<std::int32_t> index_by_offset;
      index_by_offset.assign(length, -1);
      for (std::size_t i = 0; i < nodes.size(); ++i)
        index_by_offset[nodes[i].offset] = static_cast<std::int32_t>(i);

      thread_local std::vector<std::int32_t> succ0;
      thread_local std::vector<std::int32_t> succ1;
      succ0.assign(nodes.size(), -1);
      succ1.assign(nodes.size(), -1);
      const auto successor_of = [&](std::int64_t target) -> std::int32_t {
        if (target < 0 || target >= static_cast<std::int64_t>(length))
          return -1;
        return index_by_offset[static_cast<std::size_t>(target)];
      };

      for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const Instruction ins(blob + node.offset);
        const std::int64_t next = static_cast<std::int64_t>(node.offset) + node.size;
        if (node.opcode == AngelScript::asBC_RET)
          continue;
        if (node.opcode == AngelScript::asBC_JMP) {
          succ0[i] = successor_of(next + ins.displacement());
          continue;
        }
        if (IsConditionalBranch(node.opcode)) {
          succ0[i] = successor_of(next + ins.displacement());
          succ1[i] = successor_of(next);
          continue;
        }
        if (i + 1 < nodes.size())
          succ0[i] = static_cast<std::int32_t>(i + 1);
      }

      thread_local std::vector<std::uint8_t> live;
      thread_local std::vector<std::int8_t> effect;
      live.assign(nodes.size(), 0);
      effect.assign(nodes.size(), 0);
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto access = ValueRegisterAccessOf(nodes[i].opcode);
        effect[i] = access.reads ? 1 : (access.writes ? -1 : 0);
      }
      bool changed = true;
      while (changed) {
        changed = false;
        for (std::size_t i = nodes.size(); i-- > 0;) {
          bool out = false;
          if (succ0[i] >= 0)
            out = live[static_cast<std::size_t>(succ0[i])] != 0;
          if (!out && succ1[i] >= 0)
            out = live[static_cast<std::size_t>(succ1[i])] != 0;

          const std::uint8_t in = (effect[i] > 0 || (effect[i] == 0 && out)) ? 1 : 0;
          if (in != live[i]) {
            live[i] = in;
            changed = true;
          }
        }
      }

      result.live_in.assign(length, 2);
      for (std::size_t i = 0; i < nodes.size(); ++i)
        result.live_in[nodes[i].offset] = live[i];
      result.ok = true;
    }

    [[nodiscard]] bool ValueRegisterLiveAt(const LivenessResult& liveness, std::int64_t offset, std::uint32_t length) {
      if (!liveness.ok)
        return true;
      if (offset < 0 || offset >= static_cast<std::int64_t>(length) ||
          static_cast<std::size_t>(offset) >= liveness.live_in.size())
        return false;
      return liveness.live_in[static_cast<std::size_t>(offset)] != 0;
    }

    [[nodiscard]] bool IsFusibleCompare(AngelScript::asEBCInstr opcode) noexcept {
      switch (opcode) {
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu:
      case AngelScript::asBC_CMPIi:
      case AngelScript::asBC_CMPIu:
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr:
      case AngelScript::asBC_CMPf:
      case AngelScript::asBC_CMPd:
      case AngelScript::asBC_CMPIf:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsUnsignedCompare(AngelScript::asEBCInstr opcode) noexcept {
      return opcode == AngelScript::asBC_CMPu || opcode == AngelScript::asBC_CMPIu ||
             opcode == AngelScript::asBC_CMPu64 || opcode == AngelScript::asBC_CmpPtr;
    }

    // Emits the comparison's flags without materialising -1/0/1 into the value register. Only used
    // when the following branch is the comparison's only consumer.
    void EmitDirectCompare(asmjit::x86::Assembler& a, const Emitter::Abi& abi,
                           const Instruction& ins) noexcept {
      const auto var_op32 = [&](std::int32_t var) {
        for (std::size_t i = 0; i < abi.promoted_count; ++i) {
          if (abi.promoted[i].var == var)
            return asmjit::Operand(abi.promoted[i].reg.r32());
        }
        return asmjit::Operand(asmjit::x86::dword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)));
      };
      const auto var_op64 = [&](std::int32_t var) {
        for (std::size_t i = 0; i < abi.promoted_count; ++i) {
          if (abi.promoted[i].var == var)
            return asmjit::Operand(abi.promoted[i].reg);
        }
        return asmjit::Operand(asmjit::x86::qword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)));
      };

      switch (ins.opcode()) {
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu: {
        const auto lhs = var_op32(ins.var0());
        const auto rhs = var_op32(ins.var1());
        if (lhs.is_reg() || rhs.is_reg()) {
          a.emit(asmjit::x86::Inst::kIdCmp, lhs, rhs);
        } else {
          a.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::eax, lhs);
          a.emit(asmjit::x86::Inst::kIdCmp, asmjit::x86::eax, rhs);
        }
        return;
      }
      case AngelScript::asBC_CMPIi: {
        const auto operand = var_op32(ins.var0());
        if (ins.integer() == 0 && operand.is_reg())
          a.emit(asmjit::x86::Inst::kIdTest, operand, operand);
        else
          a.emit(asmjit::x86::Inst::kIdCmp, operand, asmjit::Imm(ins.integer()));
        return;
      }
      case AngelScript::asBC_CMPIu: {
        const auto operand = var_op32(ins.var0());
        if (ins.dword() == 0 && operand.is_reg())
          a.emit(asmjit::x86::Inst::kIdTest, operand, operand);
        else
          a.emit(asmjit::x86::Inst::kIdCmp, operand, asmjit::Imm(ins.dword()));
        return;
      }
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr: {
        const auto lhs = var_op64(ins.var0());
        const auto rhs = var_op64(ins.var1());
        if (lhs.is_reg() || rhs.is_reg()) {
          a.emit(asmjit::x86::Inst::kIdCmp, lhs, rhs);
        } else {
          a.emit(asmjit::x86::Inst::kIdMov, asmjit::x86::rax, lhs);
          a.emit(asmjit::x86::Inst::kIdCmp, asmjit::x86::rax, rhs);
        }
        return;
      }
      default:
        return;
      }
    }

    void EmitDirectRelation(asmjit::x86::Assembler& a, BranchRelation relation, bool is_unsigned,
                            const asmjit::Label& taken) noexcept {
      switch (relation) {
      case BranchRelation::Equal:
        a.je(taken);
        return;
      case BranchRelation::NotEqual:
        a.jne(taken);
        return;
      case BranchRelation::Negative:
        if (is_unsigned)
          a.jb(taken);
        else
          a.jl(taken);
        return;
      case BranchRelation::NotNegative:
        if (is_unsigned)
          a.jae(taken);
        else
          a.jge(taken);
        return;
      case BranchRelation::Positive:
        if (is_unsigned)
          a.ja(taken);
        else
          a.jg(taken);
        return;
      case BranchRelation::NotPositive:
        if (is_unsigned)
          a.jbe(taken);
        else
          a.jle(taken);
        return;
      }
    }

    [[nodiscard]] bool IsBoolTestOpcode(AngelScript::asEBCInstr opcode) noexcept {
      switch (opcode) {
      case AngelScript::asBC_TZ:
      case AngelScript::asBC_TNZ:
      case AngelScript::asBC_TS:
      case AngelScript::asBC_TNS:
      case AngelScript::asBC_TP:
      case AngelScript::asBC_TNP:
        return true;
      default:
        return false;
      }
    }

    // Compare and turn the -1/0/1 result into the boolean a following TZ/TNZ/TS/TNS/TP/TNP would
    // produce, without materialising the intermediate value.
    void EmitDirectCompareBool(asmjit::x86::Assembler& a, const Emitter::Abi& abi,
                               const Instruction& ins, AngelScript::asEBCInstr test,
                               const asmjit::x86::Gp& dst32) noexcept {
      EmitDirectCompare(a, abi, ins);
      const bool is_unsigned = IsUnsignedCompare(ins.opcode());
      switch (test) {
      case AngelScript::asBC_TZ:
        a.sete(asmjit::x86::al);
        break;
      case AngelScript::asBC_TNZ:
        a.setne(asmjit::x86::al);
        break;
      case AngelScript::asBC_TS:
        if (is_unsigned)
          a.setb(asmjit::x86::al);
        else
          a.setl(asmjit::x86::al);
        break;
      case AngelScript::asBC_TNS:
        if (is_unsigned)
          a.setae(asmjit::x86::al);
        else
          a.setge(asmjit::x86::al);
        break;
      case AngelScript::asBC_TP:
        if (is_unsigned)
          a.seta(asmjit::x86::al);
        else
          a.setg(asmjit::x86::al);
        break;
      default:
        if (is_unsigned)
          a.setbe(asmjit::x86::al);
        else
          a.setle(asmjit::x86::al);
        break;
      }
      a.movzx(dst32, asmjit::x86::al);
    }

    constexpr auto kFloatScratch = asmjit::x86::xmm0;

    [[nodiscard]] bool IsFloatCompare(AngelScript::asEBCInstr opcode) noexcept {
      return opcode == AngelScript::asBC_CMPf || opcode == AngelScript::asBC_CMPd ||
             opcode == AngelScript::asBC_CMPIf;
    }

    [[nodiscard]] constexpr std::uint32_t FloatBits32(float value) noexcept {
      return std::bit_cast<std::uint32_t>(value);
    }

    void EmitDirectFloatCompare(asmjit::x86::Assembler& a, const Emitter::Abi& abi,
                                const Instruction& ins, FloatConstantPool* constants) noexcept {
      const auto op32 = [&](std::int32_t var) {
        for (std::size_t i = 0; i < abi.promoted_count; ++i) {
          if (abi.promoted[i].var == var) {
            if (abi.promoted[i].is_xmm)
              return asmjit::Operand(abi.promoted[i].vec);
            break;
          }
        }
        return asmjit::Operand(asmjit::x86::dword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)));
      };
      const auto op64 = [&](std::int32_t var) {
        for (std::size_t i = 0; i < abi.promoted_count; ++i) {
          if (abi.promoted[i].var == var) {
            if (abi.promoted[i].is_xmm)
              return asmjit::Operand(abi.promoted[i].vec);
            break;
          }
        }
        return asmjit::Operand(asmjit::x86::qword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)));
      };

      const auto is_xmm_var = [&](std::int32_t var) {
        for (std::size_t i = 0; i < abi.promoted_count; ++i) {
          if (abi.promoted[i].var == var)
            return abi.promoted[i].is_xmm;
        }
        return false;
      };
      switch (ins.opcode()) {
      case AngelScript::asBC_CMPf: {
        const auto lhs = op32(ins.var0());
        const auto rhs = op32(ins.var1());
        if (is_xmm_var(ins.var0()))
          a.emit(asmjit::x86::Inst::kIdUcomiss, lhs, rhs);
        else {
          a.emit(asmjit::x86::Inst::kIdMovss, kFloatScratch, lhs);
          a.emit(asmjit::x86::Inst::kIdUcomiss, kFloatScratch, rhs);
        }
        return;
      }
      case AngelScript::asBC_CMPd: {
        const auto lhs = op64(ins.var0());
        const auto rhs = op64(ins.var1());
        if (is_xmm_var(ins.var0()))
          a.emit(asmjit::x86::Inst::kIdUcomisd, lhs, rhs);
        else {
          a.emit(asmjit::x86::Inst::kIdMovsd, kFloatScratch, lhs);
          a.emit(asmjit::x86::Inst::kIdUcomisd, kFloatScratch, rhs);
        }
        return;
      }
      case AngelScript::asBC_CMPIf: {
        const auto constant = constants != nullptr
                                  ? asmjit::Operand(constants->Intern(a, FloatBits32(ins.single()), 4))
                                  : asmjit::Operand(asmjit::x86::xmm1);
        if (constants == nullptr) {
          a.mov(asmjit::x86::eax, asmjit::Imm(FloatBits32(ins.single())));
          a.movd(asmjit::x86::xmm1, asmjit::x86::eax);
        }
        if (is_xmm_var(ins.var0()))
          a.emit(asmjit::x86::Inst::kIdUcomiss, op32(ins.var0()), constant);
        else {
          a.emit(asmjit::x86::Inst::kIdMovss, kFloatScratch, op32(ins.var0()));
          a.emit(asmjit::x86::Inst::kIdUcomiss, kFloatScratch, constant);
        }
        return;
      }
      default:
        return;
      }
    }

    void EmitDirectFloatRelation(asmjit::x86::Assembler& a, BranchRelation relation,
                                 const asmjit::Label& taken) {
      switch (relation) {
      case BranchRelation::Equal: {
        const asmjit::Label skip = a.new_label();
        a.jp(skip);
        a.je(taken);
        a.bind(skip);
        return;
      }
      case BranchRelation::NotEqual:
        a.jp(taken);
        a.jne(taken);
        return;
      case BranchRelation::Negative: {
        const asmjit::Label skip = a.new_label();
        a.jp(skip);
        a.jb(taken);
        a.bind(skip);
        return;
      }
      case BranchRelation::NotNegative:
        a.jp(taken);
        a.jae(taken);
        return;
      case BranchRelation::Positive:
        a.jp(taken);
        a.ja(taken);
        return;
      case BranchRelation::NotPositive: {
        const asmjit::Label skip = a.new_label();
        a.jp(skip);
        a.jbe(taken);
        a.bind(skip);
        return;
      }
      }
    }

    struct PromotionPlan {
      std::array<PromotedVar, 32> vars{};
      std::size_t count = 0;
      std::array<ConstantAddress, 32> addresses{};
      std::size_t address_count = 0;
    };

    // Chooses scalar frame variables that can live in callee-saved native registers for the whole
    // function. A variable is only eligible if every instruction touching it is one the emitter has a
    // register-aware translation for, no instruction takes its address, and all accesses agree on a
    // 4- or 8-byte width.
    struct PromotionAnalyzer {
      PromotionPlan plan;
      enum class VarKind { Unknown, Int, Float, Double };
      struct VarInfo {
        std::uint8_t width = 0;
        VarKind kind = VarKind::Unknown;
        bool unsafe = false;
        std::uint32_t accesses = 0;
      };
      struct VarEntry {
        std::int32_t var;
        VarInfo info;
      };
      struct AddressEntry {
        std::uintptr_t address;
        std::uint32_t accesses;
      };
      std::vector<VarEntry>& vars;
      std::vector<AddressEntry>& addresses;
      bool has_gc_or_call_ops = false;
      bool disable_vars = false;
      bool saw_var_index = false;

      PromotionAnalyzer(std::vector<VarEntry>& storage, std::vector<AddressEntry>& address_storage)
          : vars(storage), addresses(address_storage) {}

      void TrackAddress(std::uintptr_t address) {
        if (address == 0)
          return;
        for (auto& entry : addresses) {
          if (entry.address == address) {
            ++entry.accesses;
            return;
          }
        }
        addresses.push_back({address, 1});
      }

      [[nodiscard]] VarInfo& InfoFor(std::int32_t var) {
        for (auto& entry : vars) {
          if (entry.var == var)
            return entry.info;
        }
        vars.push_back({var, {}});
        return vars.back().info;
      }

      void Note(std::int32_t var, std::uint8_t width, VarKind kind = VarKind::Unknown) {
        auto& info = InfoFor(var);
        ++info.accesses;
        if (width != 4 && width != 8) {
          info.unsafe = true;
          return;
        }
        if (info.width != 0 && info.width != width)
          info.unsafe = true;
        else
          info.width = width;
        if (kind != VarKind::Unknown) {
          if (info.kind != VarKind::Unknown && info.kind != kind)
            info.unsafe = true;
          else
            info.kind = kind;
        }
      }

      void Unsafe(std::int32_t var) {
        auto& info = InfoFor(var);
        ++info.accesses;
        info.unsafe = true;
      }

      [[nodiscard]] bool Consume(const Instruction& ins,
                                 AngelScript::asEBCInstr fused_ldv_op = AngelScript::asBC_MAXBYTECODE) {
        const auto op = ins.opcode();
        switch (op) {
        case AngelScript::asBC_PshGPtr:
        case AngelScript::asBC_PshG4:
        case AngelScript::asBC_SetG4:
        case AngelScript::asBC_CpyVtoG4:
        case AngelScript::asBC_CpyGtoV4:
        case AngelScript::asBC_LdGRdR4:
        case AngelScript::asBC_LDG:
        case AngelScript::asBC_PGA:
        case AngelScript::asBC_FuncPtr:
        case AngelScript::asBC_OBJTYPE:
          TrackAddress(static_cast<std::uintptr_t>(ins.pointer()));
          break;
        default:
          break;
        }
        switch (op) {
        // No frame-variable operand.
        case AngelScript::asBC_PopPtr:
        case AngelScript::asBC_PshGPtr:
        case AngelScript::asBC_PshC4:
        case AngelScript::asBC_PshG4:
        case AngelScript::asBC_SwapPtr:
        case AngelScript::asBC_PshC8:
        case AngelScript::asBC_PopRPtr:
        case AngelScript::asBC_PshRPtr:
        case AngelScript::asBC_CALL:
        case AngelScript::asBC_RET:
        case AngelScript::asBC_JMP:
        case AngelScript::asBC_JZ:
        case AngelScript::asBC_JNZ:
        case AngelScript::asBC_JS:
        case AngelScript::asBC_JNS:
        case AngelScript::asBC_JP:
        case AngelScript::asBC_JNP:
        case AngelScript::asBC_TZ:
        case AngelScript::asBC_TNZ:
        case AngelScript::asBC_TS:
        case AngelScript::asBC_TNS:
        case AngelScript::asBC_TP:
        case AngelScript::asBC_TNP:
        case AngelScript::asBC_INCi16:
        case AngelScript::asBC_INCi8:
        case AngelScript::asBC_DECi16:
        case AngelScript::asBC_DECi8:
        case AngelScript::asBC_INCi:
        case AngelScript::asBC_DECi:
        case AngelScript::asBC_INCf:
        case AngelScript::asBC_DECf:
        case AngelScript::asBC_INCd:
        case AngelScript::asBC_DECd:
        case AngelScript::asBC_INCi64:
        case AngelScript::asBC_DECi64:
        case AngelScript::asBC_COPY:
        case AngelScript::asBC_RDSPtr:
        case AngelScript::asBC_CALLSYS:
        case AngelScript::asBC_SUSPEND:
        case AngelScript::asBC_ALLOC:
        case AngelScript::asBC_REFCPY:
        case AngelScript::asBC_CHKREF:
        case AngelScript::asBC_PshNull:
        case AngelScript::asBC_OBJTYPE:
        case AngelScript::asBC_TYPEID:
        case AngelScript::asBC_ADDSi:
        case AngelScript::asBC_LDG:
        case AngelScript::asBC_PGA:
        case AngelScript::asBC_SetG4:
        case AngelScript::asBC_ChkRefS:
        case AngelScript::asBC_CALLINTF:
        case AngelScript::asBC_ChkNullS:
        case AngelScript::asBC_ClrHi:
        case AngelScript::asBC_JitEntry:
        case AngelScript::asBC_CallPtr:
        case AngelScript::asBC_FuncPtr:
        case AngelScript::asBC_Cast:
        case AngelScript::asBC_JLowZ:
        case AngelScript::asBC_JLowNZ:
        case AngelScript::asBC_Thiscall1:
          break;

        // `this` lives at the frame pointer itself, which is slot 0. Treating it as a pointer
        // variable lets hot member accesses use a promoted register as the base instead of reloading
        // the frame slot each time.
        case AngelScript::asBC_LoadThisR:
          Note(0, 8, VarKind::Int);
          break;

        // Supported variable accesses.
        case AngelScript::asBC_SetV4:
        case AngelScript::asBC_CpyVtoR4:
        case AngelScript::asBC_CpyRtoV4:
        case AngelScript::asBC_CpyVtoG4:
        case AngelScript::asBC_CpyGtoV4:
        case AngelScript::asBC_LdGRdR4:
        case AngelScript::asBC_PshV4:
          Note(ins.var0(), 4);
          break;

        case AngelScript::asBC_IncVi:
        case AngelScript::asBC_DecVi:
        case AngelScript::asBC_NEGi:
        case AngelScript::asBC_BNOT:
        case AngelScript::asBC_CMPIi:
        case AngelScript::asBC_CMPIu:
          Note(ins.var0(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_SetV8:
        case AngelScript::asBC_CpyVtoR8:
        case AngelScript::asBC_CpyRtoV8:
        case AngelScript::asBC_PshV8:
        case AngelScript::asBC_PshVPtr:
          Note(ins.var0(), 8);
          break;

        case AngelScript::asBC_NEGi64:
        case AngelScript::asBC_BNOT64:
          Note(ins.var0(), 8, VarKind::Int);
          break;

        case AngelScript::asBC_WRTV1:
        case AngelScript::asBC_WRTV2:
        case AngelScript::asBC_WRTV4:
        case AngelScript::asBC_RDR1:
        case AngelScript::asBC_RDR2:
        case AngelScript::asBC_RDR4:
          Note(ins.var0(), 4);
          break;
        case AngelScript::asBC_WRTV8:
        case AngelScript::asBC_RDR8:
          Note(ins.var0(), 8);
          break;

        case AngelScript::asBC_CpyVtoV4:
          Note(ins.var0(), 4);
          Note(ins.var1(), 4);
          break;

        case AngelScript::asBC_CMPi:
        case AngelScript::asBC_CMPu:
        case AngelScript::asBC_ADDIi:
        case AngelScript::asBC_SUBIi:
        case AngelScript::asBC_MULIi:
          Note(ins.var0(), 4, VarKind::Int);
          Note(ins.var1(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_CpyVtoV8:
          Note(ins.var0(), 8);
          Note(ins.var1(), 8);
          break;

        case AngelScript::asBC_CMPi64:
        case AngelScript::asBC_CMPu64:
        case AngelScript::asBC_CmpPtr:
          Note(ins.var0(), 8, VarKind::Int);
          Note(ins.var1(), 8, VarKind::Int);
          break;

        case AngelScript::asBC_BAND:
        case AngelScript::asBC_BOR:
        case AngelScript::asBC_BXOR:
        case AngelScript::asBC_BSLL:
        case AngelScript::asBC_BSRL:
        case AngelScript::asBC_BSRA:
        case AngelScript::asBC_ADDi:
        case AngelScript::asBC_SUBi:
        case AngelScript::asBC_MULi:
        case AngelScript::asBC_DIVi:
        case AngelScript::asBC_MODi:
        case AngelScript::asBC_DIVu:
        case AngelScript::asBC_MODu:
          Note(ins.var0(), 4, VarKind::Int);
          Note(ins.var1(), 4, VarKind::Int);
          Note(ins.var2(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_BAND64:
        case AngelScript::asBC_BOR64:
        case AngelScript::asBC_BXOR64:
        case AngelScript::asBC_BSLL64:
        case AngelScript::asBC_BSRL64:
        case AngelScript::asBC_BSRA64:
        case AngelScript::asBC_ADDi64:
        case AngelScript::asBC_SUBi64:
        case AngelScript::asBC_MULi64:
        case AngelScript::asBC_DIVi64:
        case AngelScript::asBC_MODi64:
        case AngelScript::asBC_DIVu64:
        case AngelScript::asBC_MODu64:
          Note(ins.var0(), 8, VarKind::Int);
          Note(ins.var1(), 8, VarKind::Int);
          Note(ins.var2(), 8, VarKind::Int);
          break;

        // Variables untouched by the emitter's register-aware paths are excluded.
        case AngelScript::asBC_NEGf:
          Note(ins.var0(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_NEGd:
          Note(ins.var0(), 8, VarKind::Double);
          break;

        case AngelScript::asBC_ADDf:
        case AngelScript::asBC_SUBf:
        case AngelScript::asBC_MULf:
        case AngelScript::asBC_DIVf:
        case AngelScript::asBC_MODf:
          Note(ins.var0(), 4, VarKind::Float);
          Note(ins.var1(), 4, VarKind::Float);
          Note(ins.var2(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_ADDd:
        case AngelScript::asBC_SUBd:
        case AngelScript::asBC_MULd:
        case AngelScript::asBC_DIVd:
        case AngelScript::asBC_MODd:
          Note(ins.var0(), 8, VarKind::Double);
          Note(ins.var1(), 8, VarKind::Double);
          Note(ins.var2(), 8, VarKind::Double);
          break;

        case AngelScript::asBC_CMPf:
          Note(ins.var0(), 4, VarKind::Float);
          Note(ins.var1(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_CMPd:
          Note(ins.var0(), 8, VarKind::Double);
          Note(ins.var1(), 8, VarKind::Double);
          break;

        case AngelScript::asBC_CMPIf:
          Note(ins.var0(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_ADDIf:
        case AngelScript::asBC_SUBIf:
        case AngelScript::asBC_MULIf:
          Note(ins.var0(), 4, VarKind::Float);
          Note(ins.var1(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_NOT:
        case AngelScript::asBC_JMPP:
        case AngelScript::asBC_SetV1:
        case AngelScript::asBC_SetV2:
          Note(ins.var0(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_PSF:
        case AngelScript::asBC_FREE:
        case AngelScript::asBC_LOADOBJ:
        case AngelScript::asBC_STOREOBJ:
        case AngelScript::asBC_ClrVPtr:
        case AngelScript::asBC_ChkNullV:
        case AngelScript::asBC_LoadRObjR:
        case AngelScript::asBC_LoadVObjR:
        case AngelScript::asBC_RefCpyV:
        case AngelScript::asBC_AllocMem:
        case AngelScript::asBC_SetListSize:
        case AngelScript::asBC_PshListElmnt:
        case AngelScript::asBC_SetListType:
          Unsafe(ins.var0());
          break;

        case AngelScript::asBC_LDV:
          if (fused_ldv_op == AngelScript::asBC_INCi || fused_ldv_op == AngelScript::asBC_DECi)
            Note(ins.var0(), 4, VarKind::Int);
          else if (fused_ldv_op == AngelScript::asBC_INCi64 || fused_ldv_op == AngelScript::asBC_DECi64)
            Note(ins.var0(), 8, VarKind::Int);
          else if (fused_ldv_op == AngelScript::asBC_INCf || fused_ldv_op == AngelScript::asBC_DECf)
            Note(ins.var0(), 4, VarKind::Float);
          else if (fused_ldv_op == AngelScript::asBC_INCd || fused_ldv_op == AngelScript::asBC_DECd)
            Note(ins.var0(), 8, VarKind::Double);
          else
            Unsafe(ins.var0());
          break;

        case AngelScript::asBC_iTOf:
        case AngelScript::asBC_fTOi:
        case AngelScript::asBC_uTOf:
        case AngelScript::asBC_fTOu:
        case AngelScript::asBC_sbTOi:
        case AngelScript::asBC_swTOi:
        case AngelScript::asBC_ubTOi:
        case AngelScript::asBC_uwTOi:
        case AngelScript::asBC_iTOb:
        case AngelScript::asBC_iTOw:
          Note(ins.var0(), 4);
          break;

        case AngelScript::asBC_i64TOd:
        case AngelScript::asBC_u64TOd:
        case AngelScript::asBC_dTOi64:
        case AngelScript::asBC_dTOu64:
          Note(ins.var0(), 8);
          break;

        // Distinct-operand conversions are bit moves between slots; the width each operand is
        // accessed at is fixed, and the slot's kind is decided by the arithmetic instructions that
        // use it, if any. This keeps conversion temporaries eligible for GPR/XMM promotion.
        case AngelScript::asBC_iTOd:
        case AngelScript::asBC_uTOd:
        case AngelScript::asBC_fTOd:
        case AngelScript::asBC_iTOi64:
        case AngelScript::asBC_uTOi64:
        case AngelScript::asBC_fTOi64:
        case AngelScript::asBC_fTOu64:
          Note(ins.var0(), 8);
          Note(ins.var1(), 4);
          break;

        case AngelScript::asBC_dTOi:
        case AngelScript::asBC_dTOu:
        case AngelScript::asBC_dTOf:
        case AngelScript::asBC_i64TOi:
        case AngelScript::asBC_i64TOf:
        case AngelScript::asBC_u64TOf:
          Note(ins.var0(), 4);
          Note(ins.var1(), 8);
          break;

        case AngelScript::asBC_POWf:
          Note(ins.var0(), 4, VarKind::Float);
          Note(ins.var1(), 4, VarKind::Float);
          Note(ins.var2(), 4, VarKind::Float);
          break;

        case AngelScript::asBC_POWd:
          Note(ins.var0(), 8, VarKind::Double);
          Note(ins.var1(), 8, VarKind::Double);
          Note(ins.var2(), 8, VarKind::Double);
          break;

        case AngelScript::asBC_POWdi:
          Note(ins.var0(), 8, VarKind::Double);
          Note(ins.var1(), 8, VarKind::Double);
          Note(ins.var2(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_POWi:
        case AngelScript::asBC_POWu:
          Note(ins.var0(), 4, VarKind::Int);
          Note(ins.var1(), 4, VarKind::Int);
          Note(ins.var2(), 4, VarKind::Int);
          break;

        case AngelScript::asBC_POWi64:
        case AngelScript::asBC_POWu64:
          Note(ins.var0(), 8, VarKind::Int);
          Note(ins.var1(), 8, VarKind::Int);
          Note(ins.var2(), 8, VarKind::Int);
          break;

        // A compiler-pushed variable index names a frame slot that later reference-taking
        // instructions can touch indirectly.
        case AngelScript::asBC_VAR:
          saw_var_index = true;
          Unsafe(ins.var0());
          break;

        // Indirect frame access: the compiler pushes the slot index with VAR, which is marked
        // unsafe; a function with no VAR cannot reach any frame slot this way, so keep the rest of
        // its locals eligible rather than disabling promotion for the whole function.
        case AngelScript::asBC_GETOBJ:
        case AngelScript::asBC_GETOBJREF:
        case AngelScript::asBC_GETREF:
          if (!saw_var_index)
            disable_vars = true;
          break;

        case AngelScript::asBC_STR:
        case AngelScript::asBC_CALLBND:
          disable_vars = true;
          break;

        default:
          disable_vars = true;
          break;
        }

        switch (op) {
        case AngelScript::asBC_CALL:
        case AngelScript::asBC_CALLINTF:
        case AngelScript::asBC_CALLSYS:
        case AngelScript::asBC_CallPtr:
        case AngelScript::asBC_Thiscall1:
        case AngelScript::asBC_ALLOC:
        case AngelScript::asBC_FREE:
        case AngelScript::asBC_Cast:
        case AngelScript::asBC_REFCPY:
        case AngelScript::asBC_RefCpyV:
        case AngelScript::asBC_LOADOBJ:
        case AngelScript::asBC_STOREOBJ:
        case AngelScript::asBC_GETOBJ:
        case AngelScript::asBC_GETOBJREF:
        case AngelScript::asBC_GETREF:
        case AngelScript::asBC_AllocMem:
        case AngelScript::asBC_SetListSize:
        case AngelScript::asBC_PshListElmnt:
        case AngelScript::asBC_SetListType:
        case AngelScript::asBC_COPY:
        case AngelScript::asBC_POWf:
        case AngelScript::asBC_POWd:
        case AngelScript::asBC_POWdi:
        case AngelScript::asBC_POWi:
        case AngelScript::asBC_POWu:
        case AngelScript::asBC_POWi64:
        case AngelScript::asBC_POWu64:
        case AngelScript::asBC_MODf:
        case AngelScript::asBC_MODd:
          has_gc_or_call_ops = true;
          break;
        default:
          break;
        }

        return true;
      }

      void Finish() {
        struct Candidate {
          PromotedVar var;
          std::uint32_t accesses;
          VarKind kind;
          bool is_address = false;
          std::uintptr_t address = 0;
        };
        thread_local std::vector<Candidate> candidates;
        candidates.clear();
        candidates.reserve(16);
        for (const auto& [var, info] : vars) {
          if (disable_vars)
            break;
          if (info.unsafe || (info.width != 4 && info.width != 8) || info.accesses == 0)
            continue;
          VarKind kind = info.kind;
          if (info.accesses == 1 && (info.width == 8 || kind == VarKind::Unknown))
            continue;
          if (kind == VarKind::Float && info.width != 4)
            continue;
          if (kind == VarKind::Double && info.width != 8)
            continue;
          // An untyped 8-byte slot can be a handle; keep those in memory whenever the function can
          // trigger the GC or hand a frame to the engine. Typed numerics are safe in registers.
          if (info.width == 8 && kind == VarKind::Unknown && has_gc_or_call_ops)
            continue;
          if (kind == VarKind::Unknown)
            kind = VarKind::Int;
          candidates.push_back({PromotedVar{var, info.width, {}, {}, false, false}, info.accesses, kind});
        }
        for (const auto& address : addresses) {
          candidates.push_back({PromotedVar{}, address.accesses, VarKind::Int, true, address.address});
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
          if (a.accesses != b.accesses)
            return a.accesses > b.accesses;
          if (a.is_address != b.is_address)
            return !a.is_address;
          if (a.is_address)
            return a.address < b.address;
          return a.var.var < b.var.var;
        });

        struct RegSlot {
          asmjit::x86::Gp gp;
          asmjit::x86::Vec vec;
          bool xmm = false;
          bool is_volatile = false;
        };
        std::array<RegSlot, 32> slot_storage{};
        std::size_t slot_count = 0;
        const auto add_slot = [&](RegSlot slot) { slot_storage[slot_count++] = slot; };
        auto slots = [&](std::size_t index) -> RegSlot& { return slot_storage[index]; };
        // Volatile registers first for leaf functions: nothing inside the function can clobber them,
        // so a function with few promoted values avoids saving callee-saved registers entirely.
        if (!has_gc_or_call_ops) {
          add_slot({asmjit::x86::r8, {}, false, true});
          add_slot({asmjit::x86::r9, {}, false, true});
          add_slot({asmjit::x86::r10, {}, false, true});
          add_slot({asmjit::x86::r11, {}, false, true});
        }
        add_slot({asmjit::x86::r15, {}, false, false});
        add_slot({asmjit::x86::rbp, {}, false, false});
        add_slot({asmjit::x86::rdi, {}, false, false});
        add_slot({asmjit::x86::rsi, {}, false, false});
        if (!has_gc_or_call_ops) {
          add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm3, true, true});
          add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm4, true, true});
          add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm5, true, true});
        }
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm6, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm7, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm8, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm9, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm10, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm11, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm12, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm13, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm14, true, false});
        add_slot({asmjit::x86::Gp{}, asmjit::x86::xmm15, true, false});

        bool used[32] = {};
        for (auto& candidate : candidates) {
          const bool wants_xmm =
              !candidate.is_address && (candidate.kind == VarKind::Float || candidate.kind == VarKind::Double);
          bool assigned = false;
          for (std::size_t i = 0; i < slot_count; ++i) {
            if (used[i] || slots(i).xmm != wants_xmm)
              continue;
            used[i] = true;
            candidate.var.is_xmm = slots(i).xmm;
            candidate.var.is_volatile = slots(i).is_volatile;
            if (wants_xmm) {
              candidate.var.vec = slots(i).vec;
              if (candidate.kind == VarKind::Float)
                candidate.var.width = 4;
            } else {
              candidate.var.reg = slots(i).gp;
            }
            assigned = true;
            break;
          }
          if (!assigned) {
            // Pools are allocated in preference order, so once one kind's slots are exhausted later
            // candidates of that kind cannot be placed. Continue to let the other pool fill.
            continue;
          }
          if (candidate.is_address)
            plan.addresses[plan.address_count++] = {candidate.address, candidate.var.reg, candidate.var.is_volatile};
          else
            plan.vars[plan.count++] = candidate.var;
        }
      }
    };

    // The condition each conditional branch actually tests, then the branch itself.
    void EmitBranch(asmjit::x86::Assembler& a, const Emitter::Abi& abi, AngelScript::asEBCInstr opcode, BranchSource source, const asmjit::Label& taken) {
      if (source == BranchSource::ValueRegister) {
        // The two low-width tests read a byte, the six others the low dword - the same width asBC_NOT
        // reads, and a different one from the pair, which is why those two cannot share a comparison.
        if (opcode == AngelScript::asBC_JLowZ || opcode == AngelScript::asBC_JLowNZ)
          a.test(abi.value.r8(), abi.value.r8());
        else
          a.test(abi.value.r32(), abi.value.r32());
      }

      EmitRelation(a, RelationTestedBy(opcode), taken);
    }

    // ------------------------------------------------------------------------
    // Direct host call marshalling
    // ------------------------------------------------------------------------
    //
    // A system function is described completely by its asCScriptFunction: the host address and
    // calling convention live in sysFuncIntf, the argument and return layouts in parameterTypes and
    // returnType. With the internal headers available the whole marshalling can be emitted inline
    // instead of calling CallSystemFunction -> CallSystemFunctionNative -> CallX64, which copies
    // every argument twice and saves ten registers per call.
    //
    // Only the shapes the Win64 ABI expresses directly are taken: fixed signatures, one host slot per
    // parameter, values in GPR/XMM with overflow stack slots, no object-by-value parameters, no hidden
    // return pointer, no auto-handle or cleanup work. Anything else returns false and the caller falls
    // back to the engine's marshaller, which stays correct for every signature by construction.
    struct DirectCallArg {
      std::int32_t src_offset = 0; // bytes from the script stack pointer
      std::uint8_t size = 0;       // 4 or 8 bytes read from the script stack
      std::uint8_t slot = 0;       // host argument slot: 0..3 register, >=4 stack
      bool fp = false;             // slot < 4 and read from XMM[slot]
      bool is_double = false;
    };

    struct DirectCallPlan {
      std::uintptr_t target = 0;
      std::uintptr_t return_type_info = 0;
      std::array<DirectCallArg, 32> args{};
      std::size_t arg_count = 0;
      std::uint8_t host_slots = 0;
      std::int32_t pop_dwords = 0;
      bool uses_stack_object = false;
      bool return_handle = false;
      bool return_float = false;
      std::uint8_t return_size = 0;
    };

    // Offset of asCContext::m_callingSystemFunction, shared with the engine's own call path. The
    // interpreter sets it around a system call so a native's SetException reaches the context.
    inline constexpr std::int32_t kOffCallingSystemFunction =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_callingSystemFunction));
    inline constexpr std::int32_t kOffContextDoSuspend =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_doSuspend));
    inline constexpr std::int32_t kOffContextStatus =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_status));
    inline constexpr std::int32_t kOffContextLineCallback =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_lineCallback));
    inline constexpr std::int32_t kOffCallStack =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_callStack));
    inline constexpr std::int32_t kOffCallStackArray =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCArray<std::size_t>, array));
    inline constexpr std::int32_t kOffCallStackLength =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCArray<std::size_t>, length));
    inline constexpr std::int32_t kOffCurrentFunction =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_currentFunction));
    inline constexpr std::int32_t kOffStackIndex =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_stackIndex));
    inline constexpr std::int32_t kOffCallStackMaxLength =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCArray<std::size_t>, maxLength));
    inline constexpr std::int32_t kOffStackBlocks =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCContext, m_stackBlocks));
    inline constexpr std::int32_t kOffEngineFunctions =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptEngine, scriptFunctions));
    inline constexpr std::int32_t kOffScriptData =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, scriptData));
    inline constexpr std::int32_t kOffScriptFuncType =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, funcType));
    inline constexpr std::int32_t kOffScriptFunctionExternalRef =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, externalRefCount));
    inline constexpr std::int32_t kOffScriptFunctionGcFlag =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, gcFlag));
    inline constexpr std::int32_t kOffSFDByteCode =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction::ScriptFunctionData, byteCode));
    inline constexpr std::int32_t kOffSFDVariableSpace =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction::ScriptFunctionData, variableSpace));
    inline constexpr std::int32_t kOffSFDStackNeeded =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction::ScriptFunctionData, stackNeeded));
    inline constexpr std::int32_t kOffSFDJitFunction =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction::ScriptFunctionData, jitFunction));
    inline constexpr std::int32_t kOffSFDVariables =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction::ScriptFunctionData, variables));
    inline constexpr std::int32_t kOffScriptObjectObjType =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptObject, objType));
    inline constexpr std::int32_t kOffObjectTypeVFT =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCObjectType, virtualFunctionTable));
    inline constexpr std::int32_t kOffScriptFunctionObjForDelegate =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, objForDelegate));
    inline constexpr std::int32_t kOffScriptFunctionFuncForDelegate =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, funcForDelegate));
    inline constexpr std::int32_t kOffScriptFunctionVfTableIdx =
        static_cast<std::int32_t>(asOFFSET(AngelScript::asCScriptFunction, vfTableIdx));
    inline constexpr std::int32_t kCodeMetadataOffset = 5;
    inline constexpr std::uint8_t kCodeMetaHasHeapVariables = 1u;

    // Out-of-line so the emitted code can call the engine's own line-callback dispatch by address.
    void InvokeLineCallback(AngelScript::asCContext* context) {
      context->CallLineCallback();
    }

    [[nodiscard]] bool BuildDirectCallPlan(const AngelScript::asCScriptFunction* descr, DirectCallPlan& plan) {
      if (descr == nullptr || descr->sysFuncIntf == nullptr || descr->sysFuncIntf->func == nullptr)
        return false;

      const auto* sys = descr->sysFuncIntf;
      if (descr->funcType != AngelScript::asFUNC_SYSTEM)
        return false;
      if (descr->IsVariadic())
        return false;

      // A bound/fixed object, multiple-inheritance adjustment, composite wrapping, auto handles and
      // argument cleanup all have host-side work this plan does not express.
      if (sys->auxiliary != nullptr || sys->baseOffset != 0 || sys->compositeOffset != 0 ||
          sys->isCompositeIndirect)
        return false;
      if (sys->hostReturnInMemory || sys->takesObjByVal || sys->returnAutoHandle)
        return false;
      if (sys->cleanArgs.GetLength() != 0)
        return false;
      for (AngelScript::asUINT i = 0; i < sys->paramAutoHandles.GetLength(); ++i) {
        if (sys->paramAutoHandles[i])
          return false;
      }

      bool obj_first = true;
      switch (sys->callConv) {
      case AngelScript::ICC_CDECL:
      case AngelScript::ICC_STDCALL:
        plan.uses_stack_object = false;
        break;
      case AngelScript::ICC_THISCALL:
      case AngelScript::ICC_CDECL_OBJFIRST:
        plan.uses_stack_object = true;
        obj_first = true;
        break;
      case AngelScript::ICC_CDECL_OBJLAST:
        plan.uses_stack_object = true;
        obj_first = false;
        break;
      default:
        return false;
      }

      const auto& ret = descr->returnType;
      if (ret.GetTokenType() == AngelScript::ttQuestion || ret.IsFuncdef())
        return false;
      // Value-type returns are either returned through a caller buffer or in several registers with
      // host-side rules of their own; references and handles are pointers and are handled below.
      if (ret.IsObject() && !ret.IsObjectHandle() && !ret.IsReference())
        return false;
      plan.return_handle = ret.IsObjectHandle() && !ret.IsReference();
      plan.return_float = sys->hostReturnFloat;
      plan.return_size = static_cast<std::uint8_t>(sys->hostReturnSize);
      if (plan.return_float) {
        if (plan.return_size != 1 && plan.return_size != 2)
          return false;
      } else if (plan.return_size > 2) {
        return false;
      }
      plan.return_type_info = reinterpret_cast<std::uintptr_t>(ret.GetTypeInfo());
      plan.target = reinterpret_cast<std::uintptr_t>(sys->func);

      const auto param_count = descr->parameterTypes.GetLength();
      if (param_count + 1 > plan.args.size())
        return false;

      struct ParamInfo {
        std::int32_t offset = 0;
        std::uint8_t size = 0;
        bool fp = false;
        bool is_double = false;
      };
      std::array<ParamInfo, 32> params{};
      const std::int32_t base = plan.uses_stack_object ? static_cast<std::int32_t>(sizeof(void*)) : 0;
      std::int32_t offset = base;
      std::int32_t param_dwords = 0;

      for (AngelScript::asUINT i = 0; i < param_count; ++i) {
        const auto& dt = descr->parameterTypes[i];
        if (dt.GetTokenType() == AngelScript::ttQuestion || dt.IsFuncdef())
          return false;
        if (dt.IsObject() && !dt.IsObjectHandle() && !dt.IsReference())
          return false; // by-value object: marshalled with a heap copy
        const auto dwords = dt.GetSizeOnStackDWords();
        // One host slot holds at most eight bytes; every supported parameter fits one.
        if (dwords != 1 && dwords != 2)
          return false;
        const bool is_fp = !dt.IsReference() && (dt.IsFloatType() || dt.IsDoubleType());
        params[i] = {offset, static_cast<std::uint8_t>(dwords * 4), is_fp,
                     is_fp && dt.IsDoubleType()};
        offset += dwords * 4;
        param_dwords += dwords;
      }
      if (param_dwords != sys->paramSize)
        return false;
      constexpr std::int32_t kPtrDwords =
          static_cast<std::int32_t>(sizeof(void*) / sizeof(AngelScript::asDWORD));
      plan.pop_dwords = param_dwords + (plan.uses_stack_object ? kPtrDwords : 0);

      const auto add_arg = [&](std::int32_t src_offset, std::uint8_t size, bool fp, bool is_double) {
        const auto slot = static_cast<std::uint8_t>(plan.host_slots++);
        plan.args[plan.arg_count++] = {src_offset, size, slot, fp && slot < 4, is_double};
      };
      const auto add_object = [&]() { add_arg(0, static_cast<std::uint8_t>(sizeof(void*)), false, false); };

      if (plan.uses_stack_object && obj_first)
        add_object();
      for (AngelScript::asUINT i = 0; i < param_count; ++i)
        add_arg(params[i].offset, params[i].size, params[i].fp, params[i].is_double);
      if (plan.uses_stack_object && !obj_first)
        add_object();

      if (plan.host_slots > 24)
        return false;
      return true;
    }

  } // namespace

  FunctionCompiler::Result FunctionCompiler::Compile(asmjit::JitRuntime& runtime, AngelScript::asIScriptFunction* func,
                                                      const Options& options) {
    Result result;

    if (func == nullptr)
      return result;

    std::vector<AngelScript::asDWORD> original_code;
    if (auto* script_func = static_cast<AngelScript::asCScriptFunction*>(func);
        script_func->scriptData != nullptr && script_func->scriptData->byteCode.GetLength() > 0) {
      const auto& byte_code = script_func->scriptData->byteCode;
      original_code.assign(byte_code.AddressOf(), byte_code.AddressOf() + byte_code.GetLength());
    }
    TransformByteCode(func);
    OptimizeByteCode(func);
    SynchronizeByteCodeReferences(func, original_code.data(), static_cast<AngelScript::asUINT>(original_code.size()));

    bool has_heap_variables = false;
    if (auto* script_func = static_cast<AngelScript::asCScriptFunction*>(func);
        script_func->scriptData != nullptr) {
      const auto& variables = script_func->scriptData->variables;
      for (AngelScript::asUINT i = 0; i < variables.GetLength(); ++i) {
        const auto* var = variables[i];
        if (var->stackOffset > 0 && var->onHeap &&
            (var->type.IsObject() || var->type.IsFuncdef())) {
          has_heap_variables = true;
          break;
        }
      }
    }

    AngelScript::asUINT length_dwords = 0;
    const auto* byte_code = func->GetByteCode(&length_dwords);
    if (byte_code == nullptr || length_dwords == 0)
      return result;

    const auto* blob = reinterpret_cast<const ByteCode*>(byte_code);
    const auto length = static_cast<std::uint32_t>(length_dwords);
    const auto blob_address = reinterpret_cast<std::uintptr_t>(blob);

    // The engine this function belongs to, resolved once and baked as an immediate into every translated
    // call. Not a micro-optimisation: the only route from a context to its engine is the virtual
    // `asIScriptContext::GetEngine`, and a translated `asBC_CALL` is the hot path of a script that calls
    // another script function in a loop, which is the shape a JIT exists for. One virtual call here
    // costs nothing, and it buys the removal of one from every such call for the life of the code.
    //
    // It cannot dangle while the code it is baked into is reachable: an engine owns its modules, and
    // this block is released through `SetJITFunction` as its own function is destroyed, which is either
    // a module discard - the engine is alive - or engine shutdown, where functions are destroyed before
    // the engine is.
    const auto engine_address = reinterpret_cast<std::uintptr_t>(func->GetEngine());

    // ------------------------------------------------------------------------
    // Pass one - find every position a block can begin at
    // ------------------------------------------------------------------------
    //
    // The walk is linear over the whole function rather than a traversal of the control flow graph,
    // because the two answer different questions. Traversal finds the blocks worth compiling;
    // walking finds the blocks that have to *exist*. A branch whose target was never given a block
    // would have to fall back to the interpreter, and since the compiler puts a JitEntry at the top
    // of every loop rather than at every branch target, that would be most backward jumps - the
    // hottest edges in the function. Declaring every branch target a block start instead keeps them
    // native, at the cost of compiling some code the VM can never reach, which is only size.
    // Sorted by offset; small enough that insertion into a flat vector beats a node-based map on
    // the translator's hot path.
    thread_local std::vector<Block> block_storage;
    block_storage.clear();
    block_storage.reserve(16);
    auto& blocks = block_storage;

    thread_local std::vector<PromotionAnalyzer::VarEntry> promotion_vars;
    thread_local std::vector<PromotionAnalyzer::AddressEntry> promotion_addresses;
    promotion_vars.clear();
    promotion_vars.reserve(16);
    promotion_addresses.clear();
    promotion_addresses.reserve(8);
    PromotionAnalyzer promotion_analyzer(promotion_vars, promotion_addresses);
    bool promotion_ok = true;

    const auto find_block = [&blocks](std::int64_t offset) -> Block* {
      if (offset < 0)
        return nullptr;
      const auto key = static_cast<std::uint32_t>(offset);
      const auto it = std::lower_bound(blocks.begin(), blocks.end(), key,
                                       [](const Block& block, std::uint32_t value) { return block.offset < value; });
      return it != blocks.end() && it->offset == key ? &*it : nullptr;
    };

    thread_local LivenessResult liveness_storage;
    liveness_storage.ok = false;
    AnalyzeValueRegisterLiveness(blob, length, liveness_storage);
    const auto& value_register_liveness = liveness_storage;

    thread_local std::vector<std::uint8_t> branch_target_mark_storage;
    branch_target_mark_storage.assign(length, 0);
    auto& branch_target_mark = branch_target_mark_storage;
    for (std::uint32_t walk_pc = 0; walk_pc < length;) {
      const Instruction walk_ins(blob + walk_pc);
      const auto walk_size = static_cast<std::uint32_t>(walk_ins.size());
      if (walk_size == 0 || walk_pc + walk_size > length)
        break;
      if (IsBranch(walk_ins.opcode())) {
        const auto target = static_cast<std::int64_t>(walk_pc) + static_cast<std::int64_t>(walk_size) +
                            walk_ins.displacement();
        if (target >= 0 && target < static_cast<std::int64_t>(length))
          branch_target_mark[static_cast<std::size_t>(target)] = 1;
      }
      walk_pc += walk_size;
    }

    const auto declare_block = [&blocks, length](std::int64_t offset, std::uint32_t jit_entry,
                                                bool loop_header = false) {
      // A target outside the function is not a block, and a JitEntry as the last instruction would
      // put one past the end. Neither is reachable from a well-formed function, but the arithmetic
      // that produces a target is a signed addition on a value read out of the bytecode, and being
      // wrong about it here would mean emitting a label and then jumping to it.
      if (offset < 0 || offset >= static_cast<std::int64_t>(length))
        return;
      const auto key = static_cast<std::uint32_t>(offset);
      const auto it = std::lower_bound(blocks.begin(), blocks.end(), key,
                                       [](const Block& block, std::uint32_t value) { return block.offset < value; });
      Block* block = nullptr;
      if (it != blocks.end() && it->offset == key) {
        block = &*it;
      } else {
        Block fresh;
        fresh.offset = key;
        block = &*blocks.insert(it, std::move(fresh));
      }
      if (jit_entry != kNoJitEntry) {
        if (block->first_jit_entry == kNoJitEntry)
          block->first_jit_entry = jit_entry;
        else
          block->extra_jit_entries.push_back(jit_entry);
      }
      if (loop_header)
        block->loop_header = true;
    };

    for (std::uint32_t pc = 0; pc < length;) {
      const Instruction ins(blob + pc);
      const auto size = static_cast<std::uint32_t>(ins.size());
      if (size == 0 || pc + size > length) {
        promotion_ok = false;
        break;
      }

      const auto next = static_cast<std::int64_t>(pc) + static_cast<std::int64_t>(size);
      AngelScript::asEBCInstr fused_ldv = AngelScript::asBC_MAXBYTECODE;
      if (ins.opcode() == AngelScript::asBC_LDV && next < length) {
        const Instruction follower(blob + next);
        const auto follower_size = follower.size();
        const auto op = follower.opcode();
        if (follower_size != 0 && next + follower_size <= length) {
          const auto after_follower = next + follower_size;
          if ((op == AngelScript::asBC_INCi || op == AngelScript::asBC_DECi ||
               op == AngelScript::asBC_INCi64 || op == AngelScript::asBC_DECi64 ||
               op == AngelScript::asBC_INCf || op == AngelScript::asBC_DECf ||
               op == AngelScript::asBC_INCd || op == AngelScript::asBC_DECd) &&
              !ValueRegisterLiveAt(value_register_liveness, after_follower, length) &&
              !branch_target_mark[static_cast<std::size_t>(next)]) {
            fused_ldv = op;
          } else if ((op == AngelScript::asBC_RDR4 || op == AngelScript::asBC_INCi ||
                      op == AngelScript::asBC_DECi) &&
                     after_follower < length &&
                     !branch_target_mark[static_cast<std::size_t>(next)]) {
            const Instruction second(blob + after_follower);
            const auto second_size = second.size();
            if (second_size != 0 && after_follower + second_size <= length &&
                !branch_target_mark[static_cast<std::size_t>(after_follower)] &&
                !ValueRegisterLiveAt(value_register_liveness, after_follower + second_size, length)) {
              const bool post = op == AngelScript::asBC_RDR4 &&
                                (second.opcode() == AngelScript::asBC_INCi || second.opcode() == AngelScript::asBC_DECi);
              const bool pre = (op == AngelScript::asBC_INCi || op == AngelScript::asBC_DECi) &&
                               second.opcode() == AngelScript::asBC_RDR4;
              if (post || pre)
                fused_ldv = pre ? op : second.opcode();
            }
          }
        }
      }
      if (promotion_ok)
        promotion_ok = promotion_analyzer.Consume(ins, fused_ldv);

      ++result.instructions_total;
      ++result.opcodes_walked[static_cast<std::uint8_t>(ins.opcode())];

      if (ins.opcode() == AngelScript::asBC_JitEntry) {
        // The block begins *after* the entry, not at it. The interpreter resumes by dispatching at
        // whatever the JIT wrote back, so the entry instruction itself is never executed natively.
        declare_block(next, pc);
      } else if (ins.opcode() == AngelScript::asBC_JMP || IsConditionalBranch(ins.opcode())) {
        // The displacement is relative to the end of the instruction, which is the same rule the
        // interpreter applies when it adds the instruction's own size back on.
        const auto branch_target = next + ins.displacement();
        declare_block(branch_target, kNoJitEntry, ins.displacement() < 0);
        if (ins.opcode() != AngelScript::asBC_JMP)
          declare_block(next, kNoJitEntry);
      }

      pc = static_cast<std::uint32_t>(next);
    }

    if (blocks.empty())
      return result;

    // ------------------------------------------------------------------------
    // Pass two - emit
    // ------------------------------------------------------------------------
    asmjit::CodeHolder code;
    code.init(runtime.environment(), runtime.cpu_features());

    ErrorCollector errors;
    code.set_error_handler(&errors);

    asmjit::x86::Assembler a(&code);

    // Every block needs a real label before anything can jump to one. A default-constructed
    // asmjit::Label is invalid, and asmjit only notices when the code is finalized - it reports
    // InvalidLabel for the whole function rather than for the jump that named one, which says nothing
    // about where the mistake is. So they are all created here, in one place, rather than at
    // whichever point a block first happens to be bound or jumped to.
    for (auto& block : blocks) {
      block.label = a.new_label();
      block.label_fast = a.new_label();
      block.dispatch = a.new_label();
    }

    if (promotion_ok)
      promotion_analyzer.Finish();
    const auto& promotion = promotion_analyzer.plan;

    FloatConstantPool constant_pool;
    Emitter::Abi abi{reg::kRegs, reg::kStackPointer, reg::kFramePointer, reg::kValueRegister};
    abi.promoted = promotion.vars.data();
    abi.promoted_count = promotion.count;
    abi.addresses = promotion.addresses.data();
    abi.address_count = promotion.address_count;
    abi.constants = &constant_pool;
    abi.avx = runtime.cpu_features().x86().has_avx();
    Emitter emitter(a, abi);

    std::array<asmjit::x86::Gp, 16> saved_registers{};
    std::size_t saved_register_count = 0;
    const auto add_saved = [&](const asmjit::x86::Gp& reg) {
      for (std::size_t i = 0; i < saved_register_count; ++i) {
        if (saved_registers[i] == reg)
          return;
      }
      saved_registers[saved_register_count++] = reg;
    };
    std::array<asmjit::x86::Vec, 16> saved_xmms{};
    std::size_t saved_xmm_count = 0;
    for (std::size_t i = 0; i < promotion.count; ++i) {
      const auto& promoted = promotion.vars[i];
      if (promoted.is_volatile)
        continue;
      if (promoted.is_xmm)
        saved_xmms[saved_xmm_count++] = promoted.vec;
      else
        add_saved(promoted.reg);
    }
    for (std::size_t i = 0; i < promotion.address_count; ++i) {
      const auto& address = promotion.addresses[i];
      if (!address.is_volatile)
        add_saved(address.reg);
    }

    // The prologue. The VM enters here with the register block in rcx and the block to run in rdx,
    // and `programPointer` left pointing at the asBC_JitEntry rather than at anything executable -
    // so the first thing that has to happen is the dispatch the interpreter would otherwise do.
    //
    // Three registers are parked here unconditionally, and every one of them has to be: all three are
    // callee-saved under the x64 convention, so a fallback that calls back into the interpreter and
    // from there into a script binding cannot have them clobbered underneath us, and anything this
    // code clobbers the caller of the compiled function was entitled to keep.
    //
    // rdi and rsi are in that set on Windows and not on SysV, which is the trap: they are argument
    // registers there and scratch here. Twenty years of x86-64 code assumes the opposite, and the
    // failure mode is a caller's live value silently replaced by half a copied object. They are
    // pushed only for a function that contains a COPY, because that is the only translation that
    // clobbers them - so a function without one saves four instructions on every single hand-off.
    //
    // The push order is reversed at every exit, and the *condition* here is the one in `emit_exit`:
    // pushing without popping corrupts the return address, popping without pushing corrupts two of
    // the caller's registers, and both are silent. They are two statements of one decision, so a
    // change to either has to be a change to both.
    //
    // The count is odd either way, which is what keeps the stack aligned. The VM calls in with rsp
    // eight bytes off a sixteen-byte boundary - the return address - and every push flips that by
    // eight, so three pushes and five both land it on a boundary and the `fmod` call the float
    // remainder translation makes is entered the way its own ABI requires. A fourth unconditional
    // push would break that, and the failure would be in the callee's vector code rather than here.
    const asmjit::Label prologue_label = a.new_label();
    const asmjit::Label self_prologue_label = a.new_label();
    // The VM calls in eight bytes off a sixteen-byte boundary, so an even number of pushes needs a pad.
    const bool stack_pad = ((4 + saved_register_count) % 2) == 0;
    const std::int32_t home_and_pad = stack_pad ? 40 : 32;
    const std::int32_t xmm_save_size = static_cast<std::int32_t>(saved_xmm_count * 16);
    const auto emit_prologue_saves = [&]() {
      a.push(asmjit::x86::rbx);
      a.push(asmjit::x86::r12);
      a.push(asmjit::x86::r13);
      a.push(reg::kValueRegister);
      for (std::size_t i = 0; i < saved_register_count; ++i)
        a.push(saved_registers[i]);
      if (xmm_save_size > 0) {
        a.sub(asmjit::x86::rsp, xmm_save_size);
        for (std::size_t i = 0; i < saved_xmm_count; ++i)
          a.movdqu(asmjit::x86::dword_ptr(asmjit::x86::rsp, static_cast<std::int32_t>(i * 16)), saved_xmms[i]);
      }
      // Keep the 32-byte home area reserved for the whole function so call sites do not bracket every
      // helper or native call with a sub/add pair. Any alignment padding folds into the same frame.
      a.sub(asmjit::x86::rsp, home_and_pad);
    };
    const auto emit_load_promoted = [&]() {
      for (std::size_t i = 0; i < promotion.count; ++i) {
        const auto& promoted = promotion.vars[i];
        const auto disp = -promoted.var * static_cast<std::int32_t>(kDwordSize);
        if (promoted.is_xmm) {
          if (promoted.width == 4)
            a.movss(promoted.vec, asmjit::x86::dword_ptr(reg::kFramePointer, disp));
          else
            a.movsd(promoted.vec, asmjit::x86::qword_ptr(reg::kFramePointer, disp));
        } else if (promoted.width == 4) {
          a.mov(promoted.reg.r32(), asmjit::x86::dword_ptr(reg::kFramePointer, disp));
        } else {
          a.mov(promoted.reg, asmjit::x86::qword_ptr(reg::kFramePointer, disp));
        }
      }
    };
    // Entry trampoline: the VM enters at the base of the allocation, which is a fixed five-byte jump
    // to the real prologue. The byte after it carries per-function metadata the fast call paths read
    // from the jitFunction pointer: bit 0 says the function has heap-backed object variables to clear.
    a.long_().jmp(prologue_label);
    a.embed_uint8(has_heap_variables ? 1u : 0u);
    a.bind(prologue_label);
    emit_prologue_saves();
    a.mov(reg::kRegs, kArgRegs);
    a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
    a.mov(reg::kFramePointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)));
    a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
    emit_load_promoted();
    for (std::size_t i = 0; i < promotion.address_count; ++i) {
      const auto& address = promotion.addresses[i];
      a.mov(address.reg, asmjit::Imm(static_cast<std::uint64_t>(address.address)));
    }
    a.jmp(kArgJitEntry);

    // Recursive self-calls already run with regs in rbx, the current value register in r14 and static
    // address registers loaded; save/restore only the frame-dependent state and promoted locals.
    a.bind(self_prologue_label);
    emit_prologue_saves();
    a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
    a.mov(reg::kFramePointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)));
    emit_load_promoted();
    a.jmp(kArgJitEntry);

    // Two native copies of every block are emitted: strict (0) services SUSPEND points individually,
    // fast (1) is selected at JitEntry while doProcessSuspend is clear and remembers only loop headers.
    int current_variant = 0;

    const auto flush_promoted = [&]() {
      for (std::size_t i = 0; i < promotion.count; ++i) {
        const auto& promoted = promotion.vars[i];
        const auto disp = -promoted.var * static_cast<std::int32_t>(kDwordSize);
        if (promoted.is_xmm) {
          if (promoted.width == 4)
            a.movss(asmjit::x86::dword_ptr(reg::kFramePointer, disp), promoted.vec);
          else
            a.movsd(asmjit::x86::qword_ptr(reg::kFramePointer, disp), promoted.vec);
        } else if (promoted.width == 4) {
          a.mov(asmjit::x86::dword_ptr(reg::kFramePointer, disp), promoted.reg.r32());
        } else {
          a.mov(asmjit::x86::qword_ptr(reg::kFramePointer, disp), promoted.reg);
        }
      }
    };

    const auto load_var64 = [&](std::int32_t var, const asmjit::x86::Gp& dst) {
      for (std::size_t i = 0; i < abi.promoted_count; ++i) {
        if (abi.promoted[i].var == var) {
          if (abi.promoted[i].is_xmm)
            a.movq(dst, abi.promoted[i].vec);
          else
            a.mov(dst, abi.promoted[i].reg);
          return;
        }
      }
      a.mov(dst, asmjit::x86::qword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)));
    };
    const auto store_var64 = [&](std::int32_t var, const asmjit::x86::Gp& src) {
      for (std::size_t i = 0; i < abi.promoted_count; ++i) {
        if (abi.promoted[i].var == var) {
          if (abi.promoted[i].is_xmm)
            a.movq(abi.promoted[i].vec, src);
          else
            a.mov(abi.promoted[i].reg, src);
          return;
        }
      }
      a.mov(asmjit::x86::qword_ptr(abi.fp, -var * static_cast<std::int32_t>(kDwordSize)), src);
    };

    // Every instruction that ends up inside a block of native code goes through here, so that the
    // total and the per-opcode histogram cannot disagree about what was translated.
    const auto count_translated = [&result, &current_variant](AngelScript::asEBCInstr opcode) {
      if (current_variant != 0)
        return;
      ++result.instructions_translated;
      ++result.opcodes_translated[static_cast<std::uint8_t>(opcode)];
    };

    // Returns to the interpreter at `resume_dwords`, publishing the registers the blocks have been
    // keeping natively. This is both the exit taken at the end of a translated run and the exit taken
    // wherever translation stops, which is why it takes the resume point as an argument rather than
    // being a single fixed epilogue.
    // Gives back the three registers the prologue parked and returns. Every exit ends here, whether it
    // published the registers first or not, so that the two lists cannot drift apart - pushing without
    // popping corrupts the return address and popping without pushing corrupts two of the caller's
    // registers, and both are silent.
    const auto emit_epilogue = [&]() {
      a.add(asmjit::x86::rsp, home_and_pad);
      if (xmm_save_size > 0) {
        for (std::size_t i = 0; i < saved_xmm_count; ++i)
          a.movdqu(saved_xmms[i], asmjit::x86::dword_ptr(asmjit::x86::rsp, static_cast<std::int32_t>(i * 16)));
        a.add(asmjit::x86::rsp, xmm_save_size);
      }
      for (std::size_t i = saved_register_count; i-- > 0;)
        a.pop(saved_registers[i]);
      a.pop(reg::kValueRegister);
      a.pop(asmjit::x86::r13);
      a.pop(asmjit::x86::r12);
      a.pop(asmjit::x86::rbx);
      a.ret();
    };

    // Every exit shares one out-of-line epilogue: a site loads the resume address and jumps there.
    // Keeping the register publishes and flushes in one place keeps the per-statement suspend stubs
    // tiny and keeps the hot code compact.
    const asmjit::Label shared_exit = a.new_label();
    const asmjit::Label publish_exit = a.new_label();
    const auto emit_exit = [&](std::int64_t resume_dwords) {
      const auto resume = blob_address + static_cast<std::uintptr_t>(resume_dwords) * sizeof(ByteCode);
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(resume)));
      a.jmp(shared_exit);
    };

    // The block that will be emitted immediately after the one being emitted, or kNoFallThrough when
    // this is the last one. Set at the top of each block below.
    //
    // Blocks are emitted in bytecode order, so "the next block" is the next one in that order and its
    // body is what this block's code is followed by in the finished function. A transfer to it is
    // therefore already written: the jump would land on the instruction that follows it, so it is
    // dropped and the block falls through instead. Every block in a loop ends this way, and the branch
    // is neither free nor neutral - it is a taken jump into the next instruction, which the branch
    // predictor handles well and the front end still pays for on every pass through the loop.
    std::uint32_t fall_through = kNoFallThrough;

    // Two native copies of every block are emitted: both share the prologue and exits; per-block
    // dispatchers pick which copy an entry lands in.
    const auto block_label = [&](const Block& block) -> const asmjit::Label& {
      return current_variant == 0 ? block.label : block.label_fast;
    };

    // Leaves the block for `target_dwords`, natively if a block was declared there and through the
    // interpreter if not. The lookup being by bytecode offset rather than by label is what keeps the
    // two representations from having to be kept in step.
    //
    // `ends_block` says this is the last thing emitted in the block. That is the caller's to know and
    // not something this can see, and it is what makes the fall-through case sound: a transfer with
    // more code after it cannot be dropped, because the code after it is what an omitted jump would
    // run into - which is how the not-taken half of a conditional branch whose taken half is an exit
    // stays a jump even when its target is the next block.
    const auto emit_transfer = [&](std::int64_t target_dwords, bool ends_block) {
      const auto* target = find_block(target_dwords);
      if (target == nullptr) {
        emit_exit(target_dwords);
        return;
      }

      if (ends_block && static_cast<std::uint32_t>(target_dwords) == fall_through)
        return;

      a.jmp(block_label(*target));
    };

    // The shared shape of a conditional transfer: branch to the target block if it has one, or to a
    // local label around the not-taken transfer when the target is an exit.
    const auto emit_conditional_transfer = [&](std::int64_t target_dwords, std::int64_t not_taken,
                                              const auto& emit_condition) {
      const auto* target_block = find_block(target_dwords);

      if (target_block != nullptr) {
        emit_condition(block_label(*target_block));
        emit_transfer(not_taken, true);
      } else {
        asmjit::Label taken = a.new_label();
        emit_condition(taken);
        emit_transfer(not_taken, false);
        a.bind(taken);
        emit_transfer(target_dwords, true);
      }
    };

    // Publishes the fields of the register block that anything reached from inside a block reads:
    // where execution is, and where the stack is. Compiled code keeps the stack pointer in a register,
    // so engine code entered mid-block would otherwise find the value it was left with however many
    // instructions ago - which is what the interpreter avoids by writing it before every instruction
    // that can re-enter it.
    //
    // `programPointer` is set to the instruction being executed rather than to the next one, because
    // that is what the engine computes a line number from when something inside the call reports an
    // error, and what it would resume at if it had to.
    const auto publish_registers = [&](std::int64_t at_dwords) {
      const auto instruction = blob_address + static_cast<std::uintptr_t>(at_dwords) * sizeof(ByteCode);
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(instruction)));
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)), asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)), reg::kStackPointer);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)), reg::kValueRegister);
      // The frame pointer is not among them, for the reason `emit_exit` gives: nothing assigns it, so
      // the field already holds what a store here would put in it.
    };

    // Calls one of the helpers in runtime.cpp by address. asmjit names a function outside the code it
    // is building by loading its address, and every address taken here belongs to this same library,
    // so there is nothing to relocate and nothing to keep in step with a symbol table.
    //
    // The thirty-two bytes reserved around the call are the four register-argument home slots this
    // platform's calling convention hands the callee - it owns `[rsp]` through `[rsp+32]` from the
    // moment it is entered and may spill its arguments there whenever it likes, without using any
    // space of its own. A call site that does not reserve them is not merely unconventional: the
    // callee who chooses to spill writes over whatever the caller kept *below* its stack pointer, and
    // what this caller keeps there is the three registers its prologue pushed and the return address
    // it was given. That is the caller's frame, so the failure is not in the helper - it is in this
    // function's own epilogue restoring registers out of slots the helper used as scratch, and in
    // returning to an address the helper overwrote.
    //
    // It was invisible for as long as every helper happened to be simple enough that the compiler had
    // no reason to write the home slots at all - which made it a property of the *helpers* rather than
    // of this code, and therefore a bug waiting for the first helper to be compiled differently. The
    // two ways it stops being invisible are worth naming, because both are ordinary: giving a helper
    // enough parameters and enough work that spilling becomes the cheapest thing to do, and calling
    // one that takes variadic arguments, whose prologue writes all four slots and the vector registers
    // behind them unconditionally. `emitter.cpp` reserves the same thirty-two bytes at every call it
    // emits, so this is that convention applied where the other half of the translator did not apply
    // it. The reservation keeps the sixteen-byte alignment the prologue's comment is about, since
    // thirty-two is a multiple of sixteen.
    const auto call_native = [&](std::uintptr_t target) {
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(target)));
      a.call(asmjit::x86::rax);
    };

    // Ends the block at `resume_dwords` if the engine code the instruction just ran left the context
    // with something to service, and carries straight on if it did not.
    //
    // The test is `doProcessSuspend`, which is a *superset* of what the interpreter checks after such
    // an instruction: every path that suspends a script or raises an exception from it sets this same
    // field on the way out, so testing it alone cannot miss either. Bailing more often than the
    // interpreter would is safe, and is why the extra margin is worth taking - the block ends where
    // the interpreter might have stopped anyway, rather than running on past a suspension a watchdog
    // is waiting for.
    //
    // The resume point is whichever offset the caller names, and the callers name it for two opposite
    // reasons. Every instruction that bails because the engine code it just ran left something to
    // service has already had its full effect - the call returned, the handle was assigned, the object
    // was released - so it names the instruction *after* it, since resuming at the instruction itself
    // would run it a second time. A suspend is the other way round: what has to run is the interpreter's
    // own handler, and the interpreter reaches it by executing the instruction, so a suspend names
    // itself.
    //
    // The exit goes out of line rather than after the branch, which is what `doProcessSuspend` being
    // false nearly always means the check is paying for: the working case is the fall-through, and the
    // exit is the rare one. Written in place the check has to be a taken branch over the exit - and
    // the exit is nine instructions, most of them a sixty-four-bit address - so every statement in a
    // loop carries its own exit in the middle of the loop's straight-line code, jumped over but still
    // there, and the loop's hot bytes are spread across cache lines they do not need. Written this way
    // the common case is a not-taken branch with nothing after it, and the exit is one branch away
    // with every other exit in the function.
    //
    // The two halves of that are one decision written in two places: the check below branches to a
    // label and stops there, and the labels it collected are bound to their exits after the last
    // block. What those exits publish is the offset to *resume* at rather than one to run again, which
    // is the one difference between these and the fault exits - the instruction that bailed has
    // already had its effect, so the interpreter must not see it twice.
    // A SUSPEND instruction: the fast path tests doProcessSuspend and falls through; the slow path
    // (out of line) runs the line callback and suspends if the callback or another thread asked for it.
    struct SuspendStub {
      asmjit::Label slow;
      asmjit::Label resume;
      std::uint32_t pc;
      std::uint32_t next;
    };
    thread_local std::vector<SuspendStub> suspend_check_storage;
    thread_local std::vector<asmjit::Label> call_handback_storage;
    thread_local std::vector<std::pair<asmjit::Label, std::uint32_t>> call_interpreter_storage;
    suspend_check_storage.clear();
    call_handback_storage.clear();
    call_interpreter_storage.clear();
    auto& suspend_check_stubs = suspend_check_storage;
    auto& call_handback_stubs = call_handback_storage;
    auto& call_interpreter_stubs = call_interpreter_storage;

    // Post-call check for an instruction that returned from engine code. `doProcessSuspend` is set
    // whenever a line callback is installed, because the interpreter's SUSPEND handler needs to see
    // it - but a CALLSYS handler only acts on it when a suspension is pending or the status left
    // active. Reading the context's own flags separates the two cases: the common line-callback call
    // keeps running natively, while a pending suspend gets its status set the way the handler would.
    struct EngineCheckStub {
      asmjit::Label slow;
      asmjit::Label resume;
      asmjit::Label bail;
      std::uint32_t resume_dwords;
    };
    thread_local std::vector<EngineCheckStub> engine_check_storage;
    engine_check_storage.clear();
    auto& engine_check_stubs = engine_check_storage;

    // A native-to-native script call: the fast path builds the callee frame inline and calls its JIT
    // entry directly; the slow stub keeps the engine's CallScriptFunction for everything the fast
    // path cannot assume (interpreter callee, stack growth, line callback, deep recursion).
    struct CallFastStub {
      asmjit::Label slow;
      asmjit::Label resume;
      asmjit::Label handback;
      asmjit::Label fast_handback;
      std::int32_t function_id;
      bool interface_call;
    };
    thread_local std::vector<CallFastStub> call_fast_storage;
    call_fast_storage.clear();
    auto& call_fast_stubs = call_fast_storage;

    struct CallPtrFastStub {
      asmjit::Label slow;
      asmjit::Label resume;
      asmjit::Label handback;
      asmjit::Label fast_handback;
      std::uint32_t pc;
      std::int32_t frame_offset;
    };
    thread_local std::vector<CallPtrFastStub> call_ptr_fast_storage;
    call_ptr_fast_storage.clear();
    auto& call_ptr_fast_stubs = call_ptr_fast_storage;

    const auto bail_if_engine_changed = [&](std::int64_t resume_dwords) {
      asmjit::Label slow = a.new_label();
      asmjit::Label resume = a.new_label();
      asmjit::Label bail = a.new_label();
      a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
      a.jne(slow);
      a.bind(resume);
      engine_check_stubs.push_back({slow, resume, bail, static_cast<std::uint32_t>(resume_dwords)});
    };

    // Every instruction that compiled a guard collects its exit here instead of emitting it in place,
    // so that the exit sits outside the straight-line code and costs the working case nothing. Each
    // entry is a label the guard branches to and the bytecode offset whose address that exit is to
    // publish - the faulting instruction's own, since the interpreter will run it again.
    thread_local std::vector<std::pair<asmjit::Label, std::uint32_t>> fault_storage;
    fault_storage.clear();
    auto& fault_stubs = fault_storage;
    thread_local std::vector<std::pair<asmjit::Label, std::uint32_t>> fast_bail_storage;
    fast_bail_storage.clear();
    auto& fast_bail_stubs = fast_bail_storage;

    // Native-to-native script call fast path, shared by direct calls and virtual method calls. The
    // fast path pushes the VM call state and prepares the callee frame inline, then calls the callee's
    // JIT entry directly; anything it cannot assume branches to an out-of-line slow stub that still
    // goes through the engine's own call routine.
    const auto emit_fast_script_call = [&](const AngelScript::asCScriptFunction* descr, std::int32_t function_id,
                                           bool interface_call, std::int64_t next) {
      publish_registers(next);

      asmjit::Label slow = a.new_label();
      asmjit::Label resume = a.new_label();
      asmjit::Label handback = a.new_label();
      asmjit::Label fast_handback = a.new_label();
      call_handback_stubs.push_back(handback);

      const auto next_address = blob_address + static_cast<std::uintptr_t>(next) * sizeof(ByteCode);

      if (!interface_call && descr == func) {
        const Block* entry_block = nullptr;
        for (const auto& candidate : blocks) {
          if (candidate.first_jit_entry == 0) {
            entry_block = &candidate;
            break;
          }
          for (const auto extra : candidate.extra_jit_entries) {
            if (extra == 0) {
              entry_block = &candidate;
              break;
            }
          }
          if (entry_block != nullptr)
            break;
        }
        if (entry_block != nullptr && descr->scriptData != nullptr) {
          const auto& sdata = *descr->scriptData;
          bool clear_heap_variables = false;
          for (AngelScript::asUINT vi = 0; vi < sdata.variables.GetLength(); ++vi) {
            const auto* variable = sdata.variables[vi];
            if (variable != nullptr && variable->onHeap &&
                (variable->type.IsObject() || variable->type.IsFuncdef())) {
              clear_heap_variables = true;
              break;
            }
          }
          const std::int32_t stack_needed = static_cast<std::int32_t>(sdata.stackNeeded);
          const std::int32_t variable_space = static_cast<std::int32_t>(sdata.variableSpace);

          a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
          a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
          a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackMaxLength));
          a.jae(slow);
          a.cmp(asmjit::x86::eax, static_cast<std::int32_t>(64 * AngelScript::CALLSTACK_FRAME_SIZE));
          a.jae(slow);
          a.mov(asmjit::x86::ecx, asmjit::Imm(stack_needed + static_cast<std::int32_t>(AngelScript::RESERVE_STACK)));
          a.shl(asmjit::x86::rcx, 2);
          a.mov(asmjit::x86::rdx, reg::kStackPointer);
          a.sub(asmjit::x86::rdx, asmjit::x86::rcx);
          a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackLength), 0);
          a.je(slow);
          a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
          a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackArray));
          a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rax, 3));
          a.cmp(asmjit::x86::rdx, asmjit::x86::r11);
          a.jb(slow);

          a.sub(asmjit::x86::rsp, 96);
          a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
          a.mov(asmjit::x86::dword_ptr(asmjit::x86::rsp, 64), asmjit::x86::ecx);
          a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackArray));
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 0), reg::kFramePointer);
          a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction));
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 8), asmjit::x86::rdx);
          a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(next_address)));
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 16), asmjit::x86::rax);
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 24), reg::kStackPointer);
          a.mov(asmjit::x86::edx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 32), asmjit::x86::rdx);
          a.add(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::CALLSTACK_FRAME_SIZE));
          a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength), asmjit::x86::ecx);

          a.mov(asmjit::x86::r8,
                asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(descr))));
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction), asmjit::x86::r8);
          a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(blob_address)));
          a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)), asmjit::x86::rax);
          a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)),
                reg::kStackPointer);
          a.mov(asmjit::x86::eax, asmjit::Imm(variable_space));
          a.shl(asmjit::x86::rax, 2);
          a.mov(asmjit::x86::rdx, reg::kStackPointer);
          a.sub(asmjit::x86::rdx, asmjit::x86::rax);
          a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)), asmjit::x86::rdx);

          if (clear_heap_variables) {
            a.mov(asmjit::x86::rcx, reg::kRegs);
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::ClearHeapVariables));
          }

          const asmjit::Label self_skip_suspend = a.new_label();
          const asmjit::Label self_check_status = a.new_label();
          const asmjit::Label self_after_callback = a.new_label();
          a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
          a.je(self_skip_suspend);
          a.mov(asmjit::x86::r10,
                asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
          a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextLineCallback), 0);
          a.je(self_after_callback);
          a.mov(asmjit::x86::rcx, asmjit::x86::r10);
          call_native(reinterpret_cast<std::uintptr_t>(&InvokeLineCallback));
          a.bind(self_after_callback);
          a.mov(asmjit::x86::r10,
                asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
          a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextDoSuspend), 0);
          a.je(self_check_status);
          a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
                static_cast<std::int32_t>(AngelScript::asEXECUTION_SUSPENDED));
          a.jmp(fast_handback);
          a.bind(self_check_status);
          a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
                static_cast<std::int32_t>(AngelScript::asEXECUTION_ACTIVE));
          a.jne(fast_handback);
          a.bind(self_skip_suspend);

          a.mov(asmjit::x86::rcx, reg::kRegs);
          a.lea(asmjit::x86::rdx, asmjit::x86::ptr(entry_block->dispatch));
          a.call(self_prologue_label);

          a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
          a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::rsp, 64));
          a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
          a.jne(fast_handback);
          a.add(asmjit::x86::rsp, 96);
          a.mov(reg::kStackPointer,
                asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
          a.mov(reg::kValueRegister,
                asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
          a.bind(resume);
          call_fast_stubs.push_back({slow, resume, handback, fast_handback, function_id, false});
          return;
        }
      }

      if (interface_call) {
        // CALLINTF on a virtual script method: object pointer at the top of the script stack, then a
        // vtable lookup on the object's type. The type pointer, vtable array and resolved method are
        // invariants of a live script object/type pair; the object itself is checked because a null
        // handle is a script-visible exception the interpreter raises from its handler.
        const auto vf_index = descr->vfTableIdx;
        a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(reg::kStackPointer));
        a.test(asmjit::x86::rax, asmjit::x86::rax);
        a.jz(slow);
        a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rax, kOffScriptObjectObjType));
        a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::rax, kOffObjectTypeVFT + kOffCallStackLength));
        a.cmp(asmjit::x86::ecx, static_cast<std::int32_t>(vf_index));
        a.jbe(slow);
        a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::rax, kOffObjectTypeVFT + kOffCallStackArray));
        a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::r9, static_cast<std::int32_t>(vf_index) * 8));
        a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::r8, kOffScriptData));
        a.test(asmjit::x86::r9, asmjit::x86::r9);
        a.jz(slow);
      } else {
        // Resolve the callee from the engine table, never baked: ids are recycled on module discard,
        // and the caller's own code is released with its module.
        a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
        a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::rax, kOffEngineFunctions + kOffCallStackArray));
        a.mov(asmjit::x86::ecx, asmjit::Imm(function_id));
        a.cmp(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::rax, kOffEngineFunctions + kOffCallStackLength));
        a.jae(slow);
        a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::r8, asmjit::x86::rcx, 3));
        a.test(asmjit::x86::r8, asmjit::x86::r8);
        a.jz(slow);
        a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::r8, kOffScriptData));
        a.test(asmjit::x86::r9, asmjit::x86::r9);
        a.jz(slow);
      }

      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackMaxLength));
      a.jae(slow);
      a.cmp(asmjit::x86::eax, static_cast<std::int32_t>(64 * AngelScript::CALLSTACK_FRAME_SIZE));
      a.jae(slow);

      a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r9, kOffSFDStackNeeded));
      a.add(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::RESERVE_STACK));
      a.shl(asmjit::x86::rcx, 2);
      a.mov(asmjit::x86::rdx, reg::kStackPointer);
      a.sub(asmjit::x86::rdx, asmjit::x86::rcx);
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackLength), 0);
      a.je(slow);
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackArray));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rax, 3));
      a.cmp(asmjit::x86::rdx, asmjit::x86::r11);
      a.jb(slow);

      // Callee must have compiled code with an entry at its first bytecode instruction.
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDJitFunction));
      a.test(asmjit::x86::r11, asmjit::x86::r11);
      a.jz(slow);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDByteCode + kOffCallStackArray));
      a.test(asmjit::x86::rdx, asmjit::x86::rdx);
      a.jz(slow);
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::rdx), static_cast<std::int32_t>(AngelScript::asBC_JitEntry));
      a.jne(slow);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::rdx, 4));
      a.test(asmjit::x86::rdx, asmjit::x86::rdx);
      a.jz(slow);

      a.sub(asmjit::x86::rsp, 96);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 32), asmjit::x86::r11);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 40), asmjit::x86::rdx);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 48), asmjit::x86::r8);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 56), asmjit::x86::r9);

      a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::rsp, 64), asmjit::x86::ecx);
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackArray));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 0), reg::kFramePointer);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 8), asmjit::x86::rdx);
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(next_address)));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 16), asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 24), reg::kStackPointer);
      a.mov(asmjit::x86::edx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 32), asmjit::x86::rdx);
      a.add(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::CALLSTACK_FRAME_SIZE));
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength), asmjit::x86::ecx);

      a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::rsp, 48));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction), asmjit::x86::r8);
      a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::rsp, 56));
      a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDByteCode + kOffCallStackArray));
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)), asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)),
            reg::kStackPointer);
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r9, kOffSFDVariableSpace));
      a.shl(asmjit::x86::rax, 2);
      a.mov(asmjit::x86::rdx, reg::kStackPointer);
      a.sub(asmjit::x86::rdx, asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)), asmjit::x86::rdx);

      const asmjit::Label no_heap_vars = a.new_label();
      a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rsp, 32));
      a.test(asmjit::x86::byte_ptr(asmjit::x86::rax, kCodeMetadataOffset),
             static_cast<std::int32_t>(kCodeMetaHasHeapVariables));
      a.jz(no_heap_vars);
      a.mov(asmjit::x86::rcx, reg::kRegs);
      call_native(reinterpret_cast<std::uintptr_t>(&runtime::ClearHeapVariables));
      a.bind(no_heap_vars);

      // PrepareScriptFunction's line-callback/suspension tail, matched order for order. Context
      // fields already describe the callee, so the callback sees the same state the interpreter
      // would show it; a requested suspension leaves the callee frame current and exits upward.
      const asmjit::Label skip_suspend_check = a.new_label();
      const asmjit::Label check_suspend_status = a.new_label();
      const asmjit::Label after_line_callback = a.new_label();
      a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
      a.je(skip_suspend_check);
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextLineCallback), 0);
      a.je(after_line_callback);
      a.mov(asmjit::x86::rcx, asmjit::x86::r10);
      call_native(reinterpret_cast<std::uintptr_t>(&InvokeLineCallback));
      a.bind(after_line_callback);
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextDoSuspend), 0);
      a.je(check_suspend_status);
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_SUSPENDED));
      a.jmp(fast_handback);
      a.bind(check_suspend_status);
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_ACTIVE));
      a.jne(fast_handback);
      a.bind(skip_suspend_check);

      a.mov(asmjit::x86::rcx, reg::kRegs);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::rsp, 40));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::rsp, 32));
      a.call(asmjit::x86::r11);

      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::rsp, 64));
      a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.jne(fast_handback);

      a.add(asmjit::x86::rsp, 96);
      a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
      a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
      a.bind(resume);

      call_fast_stubs.push_back({slow, resume, handback, fast_handback, function_id, interface_call});
    };

    const auto emit_fast_callptr = [&](std::int32_t frame_offset, std::int64_t pc_dwords,
                                       std::int64_t next) {
      asmjit::Label slow = a.new_label();
      asmjit::Label resume = a.new_label();
      asmjit::Label handback = a.new_label();
      asmjit::Label fast_handback = a.new_label();
      asmjit::Label script_resolve = a.new_label();
      asmjit::Label resolved = a.new_label();
      call_handback_stubs.push_back(handback);

      const auto next_address = blob_address + static_cast<std::uintptr_t>(next) * sizeof(ByteCode);

      a.mov(asmjit::x86::r8,
            asmjit::x86::qword_ptr(reg::kFramePointer,
                                   -frame_offset * static_cast<std::int32_t>(kDwordSize)));
      a.test(asmjit::x86::r8, asmjit::x86::r8);
      a.jz(slow);
      a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r8, kOffScriptFuncType));
      a.cmp(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::asFUNC_SCRIPT));
      a.je(script_resolve);
      a.cmp(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::asFUNC_DELEGATE));
      a.jne(slow);

      // Delegate: resolve the bound object's virtual method using the same vtable slot the engine's
      // interface call uses. The object pointer is staged in a scratch XMM register until the frame
      // checks pass, then pushed as the method's `this` before entering the frame.
      a.mov(asmjit::x86::rax,
            asmjit::x86::qword_ptr(asmjit::x86::r8, kOffScriptFunctionObjForDelegate));
      a.test(asmjit::x86::rax, asmjit::x86::rax);
      a.jz(slow);
      a.mov(asmjit::x86::r8,
            asmjit::x86::qword_ptr(asmjit::x86::r8, kOffScriptFunctionFuncForDelegate));
      a.test(asmjit::x86::r8, asmjit::x86::r8);
      a.jz(slow);
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r8, kOffScriptFuncType),
            static_cast<std::int32_t>(AngelScript::asFUNC_VIRTUAL));
      a.jne(slow);
      a.movq(asmjit::x86::xmm0, asmjit::x86::rax);
      a.mov(asmjit::x86::rax,
            asmjit::x86::qword_ptr(asmjit::x86::rax, kOffScriptObjectObjType));
      a.test(asmjit::x86::rax, asmjit::x86::rax);
      a.jz(slow);
      a.mov(asmjit::x86::ecx,
            asmjit::x86::dword_ptr(asmjit::x86::r8, kOffScriptFunctionVfTableIdx));
      a.cmp(asmjit::x86::ecx,
            asmjit::x86::dword_ptr(asmjit::x86::rax, kOffObjectTypeVFT + kOffCallStackLength));
      a.jae(slow);
      a.mov(asmjit::x86::rax,
            asmjit::x86::qword_ptr(asmjit::x86::rax, kOffObjectTypeVFT + kOffCallStackArray));
      a.test(asmjit::x86::rax, asmjit::x86::rax);
      a.jz(slow);
      a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::rax, asmjit::x86::rcx, 3));
      a.test(asmjit::x86::r8, asmjit::x86::r8);
      a.jz(slow);
      a.jmp(resolved);

      a.bind(script_resolve);
      a.pxor(asmjit::x86::xmm0, asmjit::x86::xmm0);
      a.bind(resolved);
      a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::r8, kOffScriptData));
      a.test(asmjit::x86::r9, asmjit::x86::r9);
      a.jz(slow);

      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackMaxLength));
      a.jae(slow);
      a.cmp(asmjit::x86::eax, static_cast<std::int32_t>(64 * AngelScript::CALLSTACK_FRAME_SIZE));
      a.jae(slow);
      a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r9, kOffSFDStackNeeded));
      a.add(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::RESERVE_STACK));
      a.shl(asmjit::x86::rcx, 2);
      a.mov(asmjit::x86::rdx, reg::kStackPointer);
      a.sub(asmjit::x86::rdx, asmjit::x86::rcx);
      // A delegate pushes its bound object before frame setup; account for that in the block check.
      a.sub(asmjit::x86::rdx, static_cast<std::int32_t>(kPtrSize));
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackLength), 0);
      a.je(slow);
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffStackBlocks + kOffCallStackArray));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rax, 3));
      a.cmp(asmjit::x86::rdx, asmjit::x86::r11);
      a.jb(slow);
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDJitFunction));
      a.test(asmjit::x86::r11, asmjit::x86::r11);
      a.jz(slow);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDByteCode + kOffCallStackArray));
      a.test(asmjit::x86::rdx, asmjit::x86::rdx);
      a.jz(slow);
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::rdx), static_cast<std::int32_t>(AngelScript::asBC_JitEntry));
      a.jne(slow);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::rdx, 4));
      a.test(asmjit::x86::rdx, asmjit::x86::rdx);
      a.jz(slow);

      publish_registers(next);
      {
        const asmjit::Label no_delegate_object = a.new_label();
        a.movq(asmjit::x86::rax, asmjit::x86::xmm0);
        a.test(asmjit::x86::rax, asmjit::x86::rax);
        a.jz(no_delegate_object);
        a.sub(reg::kStackPointer, static_cast<std::int32_t>(kPtrSize));
        a.mov(asmjit::x86::qword_ptr(reg::kStackPointer), asmjit::x86::rax);
        a.bind(no_delegate_object);
      }
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));

      a.sub(asmjit::x86::rsp, 96);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 32), asmjit::x86::r11);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 40), asmjit::x86::rdx);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 48), asmjit::x86::r8);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, 56), asmjit::x86::r9);

      a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::rsp, 64), asmjit::x86::ecx);
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackArray));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 0), reg::kFramePointer);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 8), asmjit::x86::rdx);
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(next_address)));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 16), asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 24), reg::kStackPointer);
      a.mov(asmjit::x86::edx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 32), asmjit::x86::rdx);
      a.add(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::CALLSTACK_FRAME_SIZE));
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength), asmjit::x86::ecx);

      a.mov(asmjit::x86::r8, asmjit::x86::qword_ptr(asmjit::x86::rsp, 48));
      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction), asmjit::x86::r8);
      a.mov(asmjit::x86::r9, asmjit::x86::qword_ptr(asmjit::x86::rsp, 56));
      a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r9, kOffSFDByteCode + kOffCallStackArray));
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)), asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)),
            reg::kStackPointer);
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r9, kOffSFDVariableSpace));
      a.shl(asmjit::x86::rax, 2);
      a.mov(asmjit::x86::rdx, reg::kStackPointer);
      a.sub(asmjit::x86::rdx, asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)), asmjit::x86::rdx);

      const asmjit::Label no_heap_vars = a.new_label();
      a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::rsp, 32));
      a.test(asmjit::x86::byte_ptr(asmjit::x86::rax, kCodeMetadataOffset),
             static_cast<std::int32_t>(kCodeMetaHasHeapVariables));
      a.jz(no_heap_vars);
      a.mov(asmjit::x86::rcx, reg::kRegs);
      call_native(reinterpret_cast<std::uintptr_t>(&runtime::ClearHeapVariables));
      a.bind(no_heap_vars);

      const asmjit::Label skip_suspend_check = a.new_label();
      const asmjit::Label check_suspend_status = a.new_label();
      const asmjit::Label after_line_callback = a.new_label();
      a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
      a.je(skip_suspend_check);
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextLineCallback), 0);
      a.je(after_line_callback);
      a.mov(asmjit::x86::rcx, asmjit::x86::r10);
      call_native(reinterpret_cast<std::uintptr_t>(&InvokeLineCallback));
      a.bind(after_line_callback);
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextDoSuspend), 0);
      a.je(check_suspend_status);
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_SUSPENDED));
      a.jmp(fast_handback);
      a.bind(check_suspend_status);
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_ACTIVE));
      a.jne(fast_handback);
      a.bind(skip_suspend_check);

      a.mov(asmjit::x86::rcx, reg::kRegs);
      a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::rsp, 40));
      a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::rsp, 32));
      a.call(asmjit::x86::r11);

      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.mov(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::rsp, 64));
      a.cmp(asmjit::x86::eax, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
      a.jne(fast_handback);
      a.add(asmjit::x86::rsp, 96);
      a.bind(resume);
      a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
      a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
      call_ptr_fast_stubs.push_back({slow, resume, handback, fast_handback,
                                     static_cast<std::uint32_t>(pc_dwords), frame_offset});
    };

    const auto emit_handle_refcopy_update = [&](const AngelScript::asITypeInfo* object_type,
                                                 std::int64_t pc_dwords, std::int64_t next_dwords) {
          const auto object_flags = object_type->GetFlags();
          const auto* owning_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
          if (object_type == reinterpret_cast<const AngelScript::asITypeInfo*>(&owning_engine->functionBehaviours)) {
            asmjit::Label slow = a.new_label();
            asmjit::Label release_done = a.new_label();
            asmjit::Label addref_done = a.new_label();
            asmjit::Label done = a.new_label();
            a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r10));
            a.test(asmjit::x86::rax, asmjit::x86::rax);
            a.jz(release_done);
            a.mov(asmjit::x86::ecx,
                  asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptFunctionExternalRef));
            a.cmp(asmjit::x86::ecx, 1);
            a.jbe(slow);
            a.mov(asmjit::x86::byte_ptr(asmjit::x86::rax, kOffScriptFunctionGcFlag), 0);
            a.lock().sub(asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptFunctionExternalRef), 1);
            a.bind(release_done);
            a.test(asmjit::x86::r11, asmjit::x86::r11);
            a.jz(addref_done);
            a.mov(asmjit::x86::byte_ptr(asmjit::x86::r11, kOffScriptFunctionGcFlag), 0);
            a.lock().add(asmjit::x86::dword_ptr(asmjit::x86::r11, kOffScriptFunctionExternalRef), 1);
            a.bind(addref_done);
            a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10), asmjit::x86::r11);
            a.jmp(done);

            a.bind(slow);
            publish_registers(pc_dwords);
            a.mov(asmjit::x86::rcx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
            a.mov(asmjit::x86::rdx, asmjit::x86::r10);
            a.mov(asmjit::x86::r8, asmjit::x86::r11);
            a.mov(asmjit::x86::r9,
                  asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::AssignHandle));
            a.mov(reg::kValueRegister,
                  asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
            bail_if_engine_changed(next_dwords);
            a.bind(done);
          } else if ((object_flags & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) == 0) {
            if ((object_flags & AngelScript::asOBJ_SCRIPT_OBJECT) != 0) {
              // Inline the refcount fast path when both sides are ordinary counted objects: release
              // needs the engine only for the last reference, addref only for a resurrected object.
              asmjit::Label slow = a.new_label();
              asmjit::Label check_source = a.new_label();
              asmjit::Label fast_mutate = a.new_label();
              asmjit::Label release_done = a.new_label();
              asmjit::Label addref_done = a.new_label();
              asmjit::Label done = a.new_label();

              a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r10));
              a.test(asmjit::x86::rax, asmjit::x86::rax);
              a.jz(check_source);
              a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptObjectRefCount));
              a.cmp(asmjit::x86::ecx, 1);
              a.jbe(slow);

              a.bind(check_source);
              a.test(asmjit::x86::r11, asmjit::x86::r11);
              a.jz(fast_mutate);
              a.test(asmjit::x86::byte_ptr(asmjit::x86::r11, kOffScriptObjectFlags),
                     static_cast<std::int32_t>(kScriptObjectHasReachedZero));
              a.jne(slow);

              a.bind(fast_mutate);
              a.test(asmjit::x86::rax, asmjit::x86::rax);
              a.jz(release_done);
              a.and_(asmjit::x86::byte_ptr(asmjit::x86::rax, kOffScriptObjectFlags),
                     static_cast<std::int32_t>(~kScriptObjectGcFlag & 0xFF));
              a.lock().sub(asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptObjectRefCount), 1);
              a.bind(release_done);

              a.test(asmjit::x86::r11, asmjit::x86::r11);
              a.jz(addref_done);
              a.and_(asmjit::x86::byte_ptr(asmjit::x86::r11, kOffScriptObjectFlags),
                     static_cast<std::int32_t>(~kScriptObjectGcFlag & 0xFF));
              a.lock().add(asmjit::x86::dword_ptr(asmjit::x86::r11, kOffScriptObjectRefCount), 1);
              a.bind(addref_done);

              a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10), asmjit::x86::r11);
              a.jmp(done);

              a.bind(slow);
              publish_registers(pc_dwords);
              a.mov(asmjit::x86::rcx, asmjit::x86::r10);
              a.mov(asmjit::x86::rdx, asmjit::x86::r11);
              call_native(reinterpret_cast<std::uintptr_t>(&runtime::AssignScriptHandle));
              a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
              bail_if_engine_changed(next_dwords);
              a.bind(done);
            } else {
              publish_registers(pc_dwords);
              a.mov(asmjit::x86::rcx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
              a.mov(asmjit::x86::rdx, asmjit::x86::r10);
              a.mov(asmjit::x86::r8, asmjit::x86::r11);
              a.mov(asmjit::x86::r9, asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
              call_native(reinterpret_cast<std::uintptr_t>(&runtime::AssignHandle));
              a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
              bail_if_engine_changed(next_dwords);
            }
          } else {
            // A type that neither counts references nor has a destructor owns nothing that could
            // raise, so there is nothing for the helper to do and the whole instruction is the store.
            // There is no call on this path, which is why nothing is published either: every exit
            // from the block writes the same three fields anyway, and no engine code runs in between
            // to read them. A script that only moves handles of such a type pays one instruction
            // where the interpreter pays a flag test and a branch.
            a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10), asmjit::x86::r11);
          }

    };

    for (int variant = 0; variant < 2; ++variant) {
      current_variant = variant;
      suspend_check_stubs.clear();
      call_handback_stubs.clear();
      call_interpreter_stubs.clear();
      engine_check_stubs.clear();
      call_fast_stubs.clear();
      call_ptr_fast_stubs.clear();
      fault_stubs.clear();
      fast_bail_stubs.clear();

    for (std::size_t block_index = 0; block_index < blocks.size(); ++block_index) {
      auto& block = blocks[block_index];
      const auto offset = block.offset;
      if (block.loop_header)
        a.align(asmjit::AlignMode::kCode, 16);
      a.bind(block_label(block));
      if (variant == 1 && block.loop_header) {
        asmjit::Label slow = a.new_label();
        a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
        a.jne(slow);
        fast_bail_stubs.emplace_back(slow, offset);
      }
      emitter.ResetBlockGuards();

      // The block whose code will follow this one's, which is the next in bytecode order - see
      // `emit_transfer`.
      fall_through = block_index + 1 < blocks.size() ? blocks[block_index + 1].offset : kNoFallThrough;

      std::uint32_t pc = offset;
      bool terminated = false;

      // Whether the instruction emitted immediately before the one being looked at is a comparison
      // that reported `Emitter::Outcome::TranslatedWithValueFlags`, which is what lets a conditional
      // branch test the flags instead of loading the value register back and comparing it against zero.
      //
      // It has to live outside the loop below, and the form of this that does not is worth spelling
      // out because it is silent. A variable declared inside the body is re-initialised before every
      // instruction, so the branch - which is the instruction *after* the comparison - reads the value
      // its own iteration just gave it and never the comparison's. That version compiles, translates
      // every comparison correctly, passes the whole suite, and folds nothing: the flags form is simply
      // never chosen. The two lines at the top of the body are what make this one mean what it says.
      bool value_flags_live = false;

      while (pc < length) {
        // What the previous iteration left, and a clean slate for this one: an instruction that does
        // not reach the emission at the bottom of this body - one of the special cases, a block
        // boundary, one that emits no code at all - therefore leaves `value_flags_live` false, which is
        // the answer that is always safe.
        const bool previous_left_value_flags = value_flags_live;
        value_flags_live = false;

        // A declared block start is where this block ends. Reaching one means control continues
        // somewhere the VM may also enter directly, so it gets its own code rather than being folded
        // in - folding would duplicate it once per predecessor.
        if (pc != offset && find_block(pc) != nullptr) {
          // Not `a.jmp` directly: this is the commonest block ending there is - it is reached by every
          // block that runs into the next declared start, which in a loop is all of them - and the
          // block it transfers to is very often the one emitted next.
          emit_transfer(pc, true);
          terminated = true;
          break;
        }

        const Instruction ins(blob + pc);
        const auto size = static_cast<std::uint32_t>(ins.size());
        if (size == 0 || pc + size > length)
          break;

        const auto next = static_cast<std::int64_t>(pc) + static_cast<std::int64_t>(size);


        if (ins.opcode() == AngelScript::asBC_RET) {
          // The return, and the instruction the SDK's own JIT guide names directly: "Some byte code
          // instructions are not meant to be converted into native code. These are usually the ones
          // that have a more global effect on the VM, e.g. the instructions that setup a call to a new
          // script function, or that return from a previous instruction." This is the second clause.
          //
          // **This instruction was translated, and then taken back out, and the numbers are the whole
          // reason.** The guide's advice is about the *frame*, and the frame is not what stopped it:
          // the engine's own `asCContext::PopCallState` pops it, reached the way the other internal
          // entry points in `runtime.cpp` are, and the version that did exactly that agreed with the
          // interpreter on every test in this suite - including a recursion four frames deep and the
          // outermost frame, which are the two exits the handler has. What stopped it is the
          // *predicate* in front of the pop.
          //
          // Whether a frame may be popped is a property of who called the function, and the only
          // published way to ask is `asIScriptContext::GetCallStateRegisters` at stack level 1: a
          // call whose body serialises the frame pointer and the stack pointer unconditionally before
          // it answers, and whose answer is the saved frame pointer being null. The interpreter reads
          // that same element out of `m_callStack` and pays a load and a compare for it. So the
          // translation replaces a cheap dispatch with an expensive call on *every* return - and a
          // return is what a call-heavy script is mostly made of.
          //
          // The call is direct rather than through the vtable - it is declared on the shadow
          // `asCContext` in `runtime.cpp` and invoked with explicit qualification, and the linker
          // error that settled how it had to be declared is recorded there - and that was tried
          // against the hypothesis that the indirection was the cost. It is not: the body is, and the
          // table below is what a direct call produces.
          //
          // Measured by building the library with this case refusing instead, and running the
          // benchmark's two arms in one process, with the interpreted column as the control: no change
          // to this instruction can touch it, and across the table it moved by a median of 0.3% and by
          // no more than 4% in either direction. `speedup` is interpreted time over compiled time, so
          // a larger number is better and the middle column is the one to want.
          //
          //   row                    interp control   translated   refused
          //   delegate_call                    0.98x        0.65x     1.23x
          //   many_short_ticks                 1.00x        0.64x     0.95x
          //   script_calls                     1.01x        0.74x     1.06x
          //   recursion                        0.99x        0.83x     1.21x
          //   member_access                    0.99x        1.03x     1.41x
          //   switch_heavy                     1.03x        1.22x     1.59x
          //   handle_guards                    0.99x        1.25x     1.67x
          //
          // Not one row improved past the control's own spread, and the rows that lose are the ones
          // with a return per few instructions of work - the shape this component exists for. Two of
          // them were *slower than the interpreter* with the translation in. The structural counters
          // say the loss is not an artifact of code layout: the translated build emits one to three
          // more blocks and five to ten percent more code, which is what translating one more
          // instruction costs and nothing beyond it.
          //
          // What would make it worth doing is a cheaper predicate, and there is not one. Each cheap
          // half is wrong on its own: `GetCallstackSize() <= 1` identifies the outermost frame, but it
          // says nothing about a *pushed state*, whose frame marker is a null frame pointer with a
          // whole call stack behind it - and that case is reached by `PushState` plus a nested
          // `Execute`, so a script handing control to itself through a system function would have that
          // return pop a marker instead of ending the execution. `IsNested` walks the call stack, so it
          // costs more than the call it would replace. The fields themselves are private, and reading
          // them out of a layout reproduced by hand is the silent failure this component's declaration
          // rule exists to avoid.
          //
          // So the block ends here and the interpreter runs the return. It costs one dispatch, on a
          // path that is otherwise as cheap as it can be: the call that led here is translated and the
          // caller resumes compiled, so what is left for the interpreter is this instruction and
          // nothing around it.
          //
          // **And it is translated anyway, behind `Options::translate_returns`, which is off.** The
          // two paragraphs above are the measurement that sets that default and this is the code that
          // makes it a default rather than a limitation: the instruction is not refused because it
          // cannot be written, and a future engine version that moves the numbers should be a flag to
          // flip rather than a translation to write again. The differential suite runs this
          // configuration too, so what is behind the flag is verified rather than merely present.
          //
          // The suite now takes the measurement rather than quoting it, and the re-taken numbers say
          // the same thing with one row added. The `fullcov` benchmark variant is this configuration;
          // six rows that reach the instruction opt into it, and each is the same script and the same
          // interpreted control as its `plain` twin. Interpreted time over compiled time, so larger is
          // better:
          //
          //   row                    plain    fullcov     coverage plain -> fullcov
          //   native_calls           1.38x      1.41x     85.7% -> 91.4%
          //   script_calls           0.99x      0.74x     82.3% -> 88.7%
          //   array_index            1.35x      0.61x     81.7% -> 92.7%
          //   recursion              1.28x      0.92x     87.8% -> 91.9%
          //   many_short_ticks       0.97x      0.74x     84.1% -> 89.9%
          //   delegate_call          1.18x      0.93x     83.7% -> 89.5%
          //
          // Five of the six lose, and the one that does not is inside the spread. Coverage rises on
          // every row, by five to eleven points, and the ratio falls - which is the same shape the
          // first measurement had and the reason the coverage column exists at all. The `array_index`
          // pair is the cleanest of them only because that row also carries `Thiscall1`, and the two
          // instructions are turned on together by that variant; the rows that carry only a return are
          // the ones to read for this instruction, and they lose by between a quarter and a third.
          //
          // The shape is the one the two exits call for. `ReturnFromScriptFunction` asks the engine's
          // own predicate and then pops the engine's own frame; on a true answer the registers
          // describe the *caller*, so the exit is bare, for the reason a translated call's is. On a
          // false answer nothing was touched, so the exit publishes this instruction and the
          // interpreter re-runs it - which is the outermost return, the one that ends the execution.
          // The interpreter's own handler does exactly this: it sets `asEXECUTION_FINISHED` and
          // returns, and the VM stops before dispatching anything else.
          if (options.translate_returns) {
            // Inline RET over the VM's own call stack: the frame-pop predicate and the pop are a
            // handful of loads and stores now that the context layout is available.
            const asmjit::Label finish = a.new_label();
            a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)),
                  reg::kValueRegister);

            a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
            a.mov(asmjit::x86::eax,
                  asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength));
            a.test(asmjit::x86::eax, asmjit::x86::eax);
            a.je(finish);

            a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackArray));
            a.mov(asmjit::x86::ecx, asmjit::x86::eax);
            a.sub(asmjit::x86::ecx, static_cast<std::int32_t>(AngelScript::CALLSTACK_FRAME_SIZE));
            a.cmp(asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3), 0);
            a.je(finish);

            // length -= CALLSTACK_FRAME_SIZE; the restored words are the caller's state.
            a.mov(asmjit::x86::eax, asmjit::x86::ecx);
            a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffCallStack + kOffCallStackLength),
                  asmjit::x86::eax);
            a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 0));
            a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackFramePointer)),
                  asmjit::x86::rdx);
            a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 8));
            a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCurrentFunction), asmjit::x86::rdx);
            a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 16));
            a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)),
                  asmjit::x86::rdx);
            a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 24));
            if (const auto words = ins.word0(); words != 0)
              a.add(asmjit::x86::rdx, asmjit::Imm(static_cast<std::int32_t>(words * 4)));
            a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)),
                  asmjit::x86::rdx);
            a.mov(asmjit::x86::edx, asmjit::x86::dword_ptr(asmjit::x86::r11, asmjit::x86::rcx, 3, 32));
            a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffStackIndex), asmjit::x86::edx);

            emit_epilogue();

            a.bind(finish);
            a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
                  static_cast<std::int32_t>(AngelScript::asEXECUTION_FINISHED));
            emit_exit(pc);

            block.emitted = true;
            count_translated(ins.opcode());
            terminated = true;
            break;
          }

          if (current_variant == 0)
            ++result.opcodes_unimplemented[static_cast<std::uint8_t>(ins.opcode())];
          const auto resume = blob_address + static_cast<std::uintptr_t>(pc) * sizeof(ByteCode);
          a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(resume)));
          a.jmp(publish_exit);
          terminated = true;
          break;
        }

        if (ins.opcode() == AngelScript::asBC_CALL || ins.opcode() == AngelScript::asBC_CALLINTF) {
          // A call into another script function, which is the one instruction the SDK's own JIT guide
          // names as not meant to be converted: "the instructions that setup a call to a new script
          // function ... When these functions are encountered, the JIT function should return the
          // control to the VM, and then the VM will execute the instruction."
          //
          // The reasoning behind that is sound and is honoured here - the frame is not built by this
          // code. What the guide is describing is the *instruction*, and the advice to hand back exists
          // because a hand-back is cheap: the compiler places a `JitEntry` after every call, so the VM
          // is going to dispatch into compiled code again a few instructions later either way.
          //
          // What this translation removes is not the frame, it is the detour. Handing back leaves the
          // block, and the VM then walks: dispatch the `asBC_CALL` handler, watch it store three
          // registers and call the engine routine that builds the frame, load the three back, dispatch
          // again - on to the callee's `asBC_JitEntry`, which publishes the three a *third* time before
          // the callee's compiled code runs. Reaching the same engine routine from inside the block
          // skips the two dispatches and two of the three publication rounds, and the callee still runs
          // natively because its own entry is where the VM resumes.
          //
          // The routine reached is `asCContext::CallScriptFunction`, which pushes the call state, makes
          // the callee current, reserves and initialises its stack and calls its line callback - the
          // VM's own stack discipline, untouched. There is no suspend test after it, unlike the native
          // call above: the exit here is unconditional, and the VM checks the execution status itself
          // before it resumes.
          //
          // `asBC_CALLINTF` is the same instruction reached through an interface, and it shares this
          // case because it shares every step of it: the interpreter's two handlers differ only in the
          // routine the resolved function is handed to, and both handlers publish, call and re-read the
          // registers in the same order. What differs is inside the engine routine - one makes the
          // callee current, the other resolves the implementation off the object's type first and can
          // find the object null - and neither is visible from here.
          //
          // That it *can* fail is worth naming, because the failure does not install a frame and this
          // exit does not publish one. It does not need to: the engine raises the exception and leaves
          // the registers describing this frame at the instruction after the call, and the exit returns
          // to the `asBC_JitEntry` that entered the block, whose handler checks the status before it
          // dispatches anything else. So a method called on a null handle unwinds exactly as it does
          // interpreted, by the VM's own check rather than by one added here.
          //
          // The published `programPointer` is the instruction *after* the call, because that is what
          // the engine stores as this frame's resume point when it pushes the call state. And the exit
          // is a bare epilogue rather than `emit_exit` for the reason that makes this instruction
          // different from every other: after the call the registers describe the *callee*, so
          // publishing this frame's pointers over them would throw the new frame away.
          if (ins.opcode() == AngelScript::asBC_CALL && options.translate_returns) {
            const auto* script_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
            const auto function_id = ins.integer();
            const AngelScript::asCScriptFunction* descr = nullptr;
            if (function_id >= 0 &&
                static_cast<AngelScript::asUINT>(function_id) < script_engine->scriptFunctions.GetLength())
              descr = script_engine->scriptFunctions[static_cast<AngelScript::asUINT>(function_id)];
            if (descr != nullptr && descr->funcType == AngelScript::asFUNC_SCRIPT && descr->scriptData != nullptr) {
              emit_fast_script_call(descr, function_id, false, next);
              block.emitted = true;
              count_translated(ins.opcode());
              pc = static_cast<std::uint32_t>(next);
              continue;
            }
          }
          if (ins.opcode() == AngelScript::asBC_CALLINTF && options.translate_returns) {
            const auto* script_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
            const auto function_id = ins.integer();
            const AngelScript::asCScriptFunction* descr = nullptr;
            if (function_id >= 0 &&
                static_cast<AngelScript::asUINT>(function_id) < script_engine->scriptFunctions.GetLength())
              descr = script_engine->scriptFunctions[static_cast<AngelScript::asUINT>(function_id)];
            if (descr != nullptr && descr->funcType == AngelScript::asFUNC_VIRTUAL && descr->vfTableIdx >= 0) {
              emit_fast_script_call(descr, function_id, true, next);
              block.emitted = true;
              count_translated(ins.opcode());
              pc = static_cast<std::uint32_t>(next);
              continue;
            }
          }

          publish_registers(next);

          a.mov(asmjit::x86::rcx, reg::kRegs);
          a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
          a.mov(asmjit::x86::r8d, asmjit::Imm(static_cast<std::int32_t>(ins.integer())));
          call_native(reinterpret_cast<std::uintptr_t>(
              ins.opcode() == AngelScript::asBC_CALLINTF ? &runtime::EnterInterfaceMethod
                                                         : &runtime::EnterScriptFunction));

          // The helper reports true when the callee ran to completion natively and popped its own
          // frame. In that case the caller resumes right here; otherwise the callee frame is current
          // and the caller leaves through a bare epilogue so the VM continues in the callee.
          asmjit::Label hand_back = a.new_label();
          a.test(asmjit::x86::al, asmjit::x86::al);
          a.je(hand_back);
          call_handback_stubs.push_back(hand_back);

          a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
          a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));

          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_CallPtr) {
          emit_fast_callptr(ins.sword0(), pc, next);
          bail_if_engine_changed(next);

          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        // `asBC_Thiscall1` joins this case behind `Options::translate_object_method_calls`, off by
        // default, because the translation *is* this one: the instruction is a faster spelling of
        // `asBC_CALLSYS` for one signature - a method on an object type returning a reference and
        // taking one four-byte integer - and the interpreter's handler differs from the CALLSYS
        // handler only in the call it makes, with an identical suspend-and-exception tail after it.
        // The fast spelling reaches `asCScriptEngine::CallObjectMethodRetPtr`, which takes no context
        // and therefore cannot set `m_callingSystemFunction`; that field is what `SetException` gates
        // a raise on, so a translation reaching that routine directly runs methods whose failures are
        // silently dropped. `CallSystemFunction` is the one faithful route - it reproduces the fast
        // path's null check, its exception and its value-register write, and sets the field itself -
        // and it is exactly the marshaller the instruction exists to avoid paying for. The emitter's
        // `asBC_Thiscall1` paragraph has the measurements; they are what the default is set from.
        if (ins.opcode() == AngelScript::asBC_VAR && next < length && find_block(next) == nullptr) {
          const Instruction psh(blob + next);
          const auto psh_size = psh.size();
          const std::int64_t after_psh = next + psh_size;
          if (psh.opcode() == AngelScript::asBC_PshVPtr && psh_size != 0 &&
              after_psh < length && find_block(after_psh) == nullptr) {
            const Instruction getref(blob + after_psh);
            const auto get_size = getref.size();
            const std::int64_t after_get = after_psh + get_size;
            if (getref.opcode() == AngelScript::asBC_GETREF && get_size != 0 &&
                getref.word0() == 2 && after_get < length && find_block(after_get) == nullptr) {
              const Instruction call(blob + after_get);
              const auto call_op = call.opcode();
              const bool call_allowed = call_op == AngelScript::asBC_CALLSYS ||
                                        (options.translate_object_method_calls && call_op == AngelScript::asBC_Thiscall1);
              if (call_allowed) {
                const auto* script_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
                const auto function_id = call.integer();
                const AngelScript::asCScriptFunction* descr = nullptr;
                if (function_id >= 0 &&
                    static_cast<AngelScript::asUINT>(function_id) < script_engine->scriptFunctions.GetLength())
                  descr = script_engine->scriptFunctions[static_cast<AngelScript::asUINT>(function_id)];
                DirectCallPlan plan;
                if (BuildDirectCallPlan(descr, plan) && plan.arg_count == 2 && plan.host_slots <= 2 &&
                    plan.pop_dwords == 4 && !plan.args[0].fp && !plan.args[1].fp &&
                    plan.args[0].size == 8 && plan.args[1].size == 8 &&
                    plan.args[0].src_offset == 0 && plan.args[1].src_offset == 8) {
                  const std::int64_t call_next = after_get + call.size();
                  publish_registers(after_get);
                  if (plan.return_type_info != 0) {
                    a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(plan.return_type_info)));
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectType)),
                          asmjit::x86::rax);
                  } else {
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectType)), 0);
                  }
                  a.mov(asmjit::x86::r10,
                        asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
                  a.mov(asmjit::x86::r11,
                        asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(descr))));
                  a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallingSystemFunction), asmjit::x86::r11);

                  load_var64(psh.var0(), asmjit::x86::r8);
                  a.lea(asmjit::x86::r9,
                        asmjit::x86::ptr(reg::kFramePointer,
                                         -ins.var0() * static_cast<std::int32_t>(kDwordSize)));
                  if (plan.uses_stack_object) {
                    asmjit::Label null_object = a.new_label();
                    a.test(asmjit::x86::r8, asmjit::x86::r8);
                    a.je(null_object);
                    fault_stubs.emplace_back(null_object, static_cast<std::uint32_t>(after_get));
                  }
                  a.mov(asmjit::x86::rcx, reg::kRegs);
                  a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(plan.target)));
                  std::uintptr_t helper = 0;
                  if (!plan.return_float) {
                    helper = reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFast2);
                  } else if (plan.return_size == 1) {
                    helper = reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastF2);
                  } else {
                    helper = reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastD2);
                  }
                  call_native(helper);

                  if (plan.return_handle) {
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectRegister)),
                          asmjit::x86::rax);
                  } else if (plan.return_size == 1) {
                    a.mov(reg::kValueRegister.r32(), asmjit::x86::eax);
                  } else {
                    a.mov(reg::kValueRegister, asmjit::x86::rax);
                  }
                  bail_if_engine_changed(call_next);

                  block.emitted = true;
                  count_translated(ins.opcode());
                  count_translated(psh.opcode());
                  count_translated(getref.opcode());
                  count_translated(call_op);
                  pc = static_cast<std::uint32_t>(call_next);
                  continue;
                }
              }
            }
          }
        }

        if (next < length && find_block(next) == nullptr &&
            (ins.opcode() == AngelScript::asBC_PSF || ins.opcode() == AngelScript::asBC_PshV4 ||
             ins.opcode() == AngelScript::asBC_PshV8 || ins.opcode() == AngelScript::asBC_PshC4 ||
             ins.opcode() == AngelScript::asBC_PshC8 || ins.opcode() == AngelScript::asBC_PshVPtr ||
             ins.opcode() == AngelScript::asBC_PGA)) {
          struct PushedArg {
            AngelScript::asEBCInstr op = AngelScript::asBC_PopPtr;
            std::int32_t var = 0;
            std::uint64_t imm = 0;
            std::uint8_t size = 0;
            std::int32_t stack_offset = 0;
          };
          std::array<PushedArg, 8> pushes{};
          std::size_t push_count = 0;
          std::int64_t cursor = pc;
          bool pattern_ok = true;
          while (cursor < length && push_count < pushes.size()) {
            if (cursor != pc && find_block(cursor) != nullptr) {
              pattern_ok = false;
              break;
            }
            const Instruction p(blob + cursor);
            PushedArg pa;
            pa.op = p.opcode();
            if (pa.op == AngelScript::asBC_PSF) {
              pa.var = p.var0();
              pa.size = 8;
            } else if (pa.op == AngelScript::asBC_PshV4) {
              pa.var = p.var0();
              pa.size = 4;
            } else if (pa.op == AngelScript::asBC_PshV8 || pa.op == AngelScript::asBC_PshVPtr) {
              pa.var = p.var0();
              pa.size = 8;
            } else if (pa.op == AngelScript::asBC_PshC4) {
              pa.imm = p.dword();
              pa.size = 4;
            } else if (pa.op == AngelScript::asBC_PshC8) {
              pa.imm = p.qword();
              pa.size = 8;
            } else if (pa.op == AngelScript::asBC_PGA) {
              pa.imm = p.pointer();
              pa.size = 8;
            } else {
              break;
            }
            if (p.size() == 0) {
              pattern_ok = false;
              break;
            }
            pushes[push_count++] = pa;
            cursor += p.size();
            if (cursor >= length)
              break;
            const Instruction after(blob + cursor);
            const auto next_op = after.opcode();
            if (after.size() == 0 ||
                (next_op != AngelScript::asBC_PSF && next_op != AngelScript::asBC_PshV4 &&
                 next_op != AngelScript::asBC_PshV8 && next_op != AngelScript::asBC_PshC4 &&
                 next_op != AngelScript::asBC_PshC8 && next_op != AngelScript::asBC_PshVPtr &&
                 next_op != AngelScript::asBC_PGA))
              break;
          }
          if (pattern_ok && push_count > 0 && cursor < length && find_block(cursor) == nullptr) {
            std::int32_t cumulative = 0;
            for (std::size_t pi = push_count; pi-- > 0;) {
              pushes[pi].stack_offset = cumulative;
              cumulative += pushes[pi].size;
            }
            const Instruction call(blob + cursor);
            const auto call_op = call.opcode();
            const bool call_allowed = call_op == AngelScript::asBC_CALLSYS ||
                                      (options.translate_object_method_calls && call_op == AngelScript::asBC_Thiscall1);
            if (call_allowed) {
              const auto* script_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
              const auto function_id = call.integer();
              const AngelScript::asCScriptFunction* descr = nullptr;
              if (function_id >= 0 &&
                  static_cast<AngelScript::asUINT>(function_id) < script_engine->scriptFunctions.GetLength())
                descr = script_engine->scriptFunctions[static_cast<AngelScript::asUINT>(function_id)];
              DirectCallPlan plan;
              if (BuildDirectCallPlan(descr, plan) && plan.arg_count == push_count &&
                  plan.pop_dwords * static_cast<std::int32_t>(kDwordSize) == cumulative &&
                  plan.arg_count > 0 && plan.arg_count <= 5 && plan.host_slots <= 5) {
                std::array<std::size_t, 8> arg_push{};
                bool plan_ok = true;
                int arg_kinds_code = 0;
                for (std::size_t ai = 0; ai < plan.arg_count; ++ai) {
                  const auto& arg = plan.args[ai];
                  bool found = false;
                  for (std::size_t pi = 0; pi < push_count; ++pi) {
                    if (pushes[pi].stack_offset == arg.src_offset && pushes[pi].size == arg.size) {
                      for (std::size_t prev = 0; prev < ai; ++prev) {
                        if (arg_push[prev] == pi)
                          found = false;
                      }
                      if (!found) {
                        arg_push[ai] = pi;
                        found = true;
                        break;
                      }
                    }
                  }
                  if (!found) {
                    plan_ok = false;
                    break;
                  }
                  if (arg.fp)
                    arg_kinds_code |= 1 << ai;
                }
                const int return_kind = plan.return_float ? 1 : 0;
                void* helper_ptr = nullptr;
                if (plan_ok) {
                  helper_ptr = runtime::SelectNativeFastHelper(return_kind,
                                                               static_cast<int>(plan.arg_count),
                                                               arg_kinds_code);
                  if (helper_ptr == nullptr)
                    plan_ok = false;
                }
                if (plan_ok) {
                  const std::int64_t call_next = cursor + call.size();
                  publish_registers(cursor);
                  if (plan.return_type_info != 0) {
                    a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(plan.return_type_info)));
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectType)),
                          asmjit::x86::rax);
                  } else {
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectType)), 0);
                  }
                  a.mov(asmjit::x86::r10,
                        asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
                  a.mov(asmjit::x86::r11,
                        asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(descr))));
                  a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallingSystemFunction), asmjit::x86::r11);

                  const auto load_arg_into = [&](const PushedArg& pa, const asmjit::x86::Gp& dst) {
                    if (pa.op == AngelScript::asBC_PSF) {
                      a.lea(dst, asmjit::x86::ptr(reg::kFramePointer,
                                                  -pa.var * static_cast<std::int32_t>(kDwordSize)));
                      return;
                    }
                    if (pa.op == AngelScript::asBC_PshC4) {
                      a.mov(dst.r32(), asmjit::Imm(static_cast<std::uint32_t>(pa.imm)));
                      return;
                    }
                    if (pa.op == AngelScript::asBC_PshC8 || pa.op == AngelScript::asBC_PGA) {
                      a.mov(dst, asmjit::Imm(pa.imm));
                      return;
                    }
                    const PromotedVar* promoted = nullptr;
                    for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
                      if (abi.promoted[pi].var == pa.var) {
                        promoted = &abi.promoted[pi];
                        break;
                      }
                    }
                    const bool wide = pa.size == 8;
                    if (promoted != nullptr && promoted->is_xmm) {
                      if (wide)
                        a.movq(dst, promoted->vec);
                      else
                        a.movd(dst.r32(), promoted->vec);
                    } else if (promoted != nullptr) {
                      if (wide)
                        a.mov(dst, promoted->reg);
                      else
                        a.mov(dst.r32(), promoted->reg.r32());
                    } else if (wide) {
                      a.mov(dst, asmjit::x86::qword_ptr(
                                    reg::kFramePointer,
                                    -pa.var * static_cast<std::int32_t>(kDwordSize)));
                    } else {
                      a.mov(dst.r32(), asmjit::x86::dword_ptr(
                                           reg::kFramePointer,
                                           -pa.var * static_cast<std::int32_t>(kDwordSize)));
                    }
                  };

                  std::size_t obj_ai = plan.arg_count;
                  if (plan.uses_stack_object) {
                    for (std::size_t ai = 0; ai < plan.arg_count; ++ai) {
                      if (plan.args[ai].src_offset == 0) {
                        obj_ai = ai;
                        break;
                      }
                    }
                  }
                  const bool has_object_guard =
                      plan.uses_stack_object && obj_ai < plan.arg_count &&
                      pushes[arg_push[obj_ai]].op != AngelScript::asBC_PSF;
                  std::size_t guarded_obj_ai = plan.arg_count;
                  const int stack_bytes =
                      plan.arg_count >= 3
                          ? ((32 + (static_cast<int>(plan.arg_count) - 2) * 8 + 15) & ~15)
                          : 0;

                  const auto test_object_guard = [&](const asmjit::x86::Gp& reg) {
                    asmjit::Label null_object = a.new_label();
                    a.test(reg, reg);
                    a.je(null_object);
                    fault_stubs.emplace_back(null_object, static_cast<std::uint32_t>(cursor));
                  };
                  const auto load_fp_to_xmm = [&](const PushedArg& pa, const asmjit::x86::Vec& dst) {
                    load_arg_into(pa, asmjit::x86::rax);
                    if (pa.size == 4)
                      a.movd(dst, asmjit::x86::eax);
                    else
                      a.movq(dst, asmjit::x86::rax);
                  };

                  for (std::size_t ai = 0; ai < plan.arg_count && ai < 2; ++ai) {
                    const auto& arg = plan.args[ai];
                    const PushedArg& pa = pushes[arg_push[ai]];
                    if (arg.fp) {
                      load_fp_to_xmm(pa, ai == 0 ? asmjit::x86::xmm2 : asmjit::x86::xmm3);
                    } else {
                      const auto dst = ai == 0 ? asmjit::x86::r8 : asmjit::x86::r9;
                      load_arg_into(pa, dst);
                      if (has_object_guard && obj_ai == ai)
                        test_object_guard(dst);
                    }
                  }
                  if (has_object_guard && obj_ai >= 2) {
                    load_arg_into(pushes[arg_push[obj_ai]], asmjit::x86::r11);
                    test_object_guard(asmjit::x86::r11);
                    guarded_obj_ai = obj_ai;
                  }
                  if (stack_bytes > 0)
                    a.sub(asmjit::x86::rsp, stack_bytes);
                  for (std::size_t ai = 2; ai < plan.arg_count; ++ai) {
                    const std::int32_t slot = 32 + (static_cast<std::int32_t>(ai) - 2) * 8;
                    if (guarded_obj_ai == ai) {
                      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, slot), asmjit::x86::r11);
                    } else {
                      load_arg_into(pushes[arg_push[ai]], asmjit::x86::rax);
                      a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, slot), asmjit::x86::rax);
                    }
                  }
                  a.mov(asmjit::x86::rcx, reg::kRegs);
                  a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(plan.target)));
                  call_native(reinterpret_cast<std::uintptr_t>(helper_ptr));
                  if (stack_bytes > 0)
                    a.add(asmjit::x86::rsp, stack_bytes);
                  if (plan.return_handle) {
                    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectRegister)),
                          asmjit::x86::rax);
                  } else if (plan.return_size == 1) {
                    a.mov(reg::kValueRegister.r32(), asmjit::x86::eax);
                  } else {
                    a.mov(reg::kValueRegister, asmjit::x86::rax);
                  }
                  bail_if_engine_changed(call_next);

                  block.emitted = true;
                  for (std::size_t pi = 0; pi < push_count; ++pi)
                    count_translated(pushes[pi].op);
                  count_translated(call_op);
                  pc = static_cast<std::uint32_t>(call_next);
                  continue;
                }
              }
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_CALLSYS ||
            (options.translate_object_method_calls && ins.opcode() == AngelScript::asBC_Thiscall1)) {
          // Direct host call for the signatures the Win64 ABI expresses without engine help. The
          // fallback below still handles everything else, including generic/variadic calls and any
          // calling convention the plan refuses.
          if (ins.opcode() == AngelScript::asBC_CALLSYS || ins.opcode() == AngelScript::asBC_Thiscall1) {
            const auto* script_engine = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
            const auto function_id = ins.integer();
            const AngelScript::asCScriptFunction* descr = nullptr;
            if (function_id >= 0 &&
                static_cast<AngelScript::asUINT>(function_id) < script_engine->scriptFunctions.GetLength())
              descr = script_engine->scriptFunctions[static_cast<AngelScript::asUINT>(function_id)];

            DirectCallPlan plan;
            if (BuildDirectCallPlan(descr, plan)) {
              publish_registers(pc);

              // A method call's object pointer is the first word of the argument block and the engine
              // raises before touching anything if it is null. Handing the instruction back lets the
              // interpreter produce the exact exception and stack behaviour.
              if (plan.uses_stack_object) {
                asmjit::Label null_object = a.new_label();
                a.cmp(asmjit::x86::qword_ptr(reg::kStackPointer), 0);
                a.je(null_object);
                fault_stubs.emplace_back(null_object, static_cast<std::uint32_t>(pc));
              }

              // CallSystemFunction publishes the return type before the host call and marks the
              // context as inside a system call so a native can raise a script exception.
              a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(plan.return_type_info)));
              a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectType)), asmjit::x86::rax);
              a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
              a.mov(asmjit::x86::r11,
                    asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(descr))));
              a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffCallingSystemFunction), asmjit::x86::r11);

              // Pre-marshal into the host-slot buffer and call through the guarded helper, which
              // wraps CallX64 in the engine's C++ exception conversion. Calls made directly from
              // generated code would have no catch frame for a throwing native.
              bool fast_direct = plan.arg_count <= 2;
              for (std::size_t i = 0; i < plan.arg_count; ++i)
                fast_direct = fast_direct && !plan.args[i].fp;
              if (fast_direct) {
                a.mov(asmjit::x86::rcx, reg::kRegs);
                a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(plan.target)));
                for (std::size_t i = 0; i < plan.arg_count; ++i) {
                  const auto& arg = plan.args[i];
                  const auto dst = i == 0 ? asmjit::x86::r8 : asmjit::x86::r9;
                  if (arg.size == 4)
                    a.mov(dst.r32(), asmjit::x86::dword_ptr(reg::kStackPointer, arg.src_offset));
                  else
                    a.mov(dst, asmjit::x86::qword_ptr(reg::kStackPointer, arg.src_offset));
                }
                std::uintptr_t helper = 0;
                if (!plan.return_float) {
                  helper = plan.arg_count == 0 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFast0)
                           : plan.arg_count == 1 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFast1)
                                                 : reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFast2);
                } else if (plan.return_size == 1) {
                  helper = plan.arg_count == 0 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastF0)
                           : plan.arg_count == 1 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastF1)
                                                 : reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastF2);
                } else {
                  helper = plan.arg_count == 0 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastD0)
                           : plan.arg_count == 1 ? reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastD1)
                                                 : reinterpret_cast<std::uintptr_t>(&runtime::CallNativeFastD2);
                }
                call_native(helper);
              } else {
                const std::int32_t kStructOffset = 32;
                const std::int32_t kFrameSize =
                    kStructOffset + ((static_cast<std::int32_t>(sizeof(runtime::NativeCallArgs)) + 15) & ~15);
                const std::int32_t all_base = kStructOffset +
                    static_cast<std::int32_t>(offsetof(runtime::NativeCallArgs, all));
                const std::int32_t floats_base = kStructOffset +
                    static_cast<std::int32_t>(offsetof(runtime::NativeCallArgs, floats));
                a.sub(asmjit::x86::rsp, kFrameSize);

                for (std::size_t i = 0; i < plan.arg_count; ++i) {
                  const auto& arg = plan.args[i];
                  if (arg.size == 4)
                    a.mov(asmjit::x86::eax,
                          asmjit::x86::dword_ptr(reg::kStackPointer, arg.src_offset));
                  else
                    a.mov(asmjit::x86::rax,
                          asmjit::x86::qword_ptr(reg::kStackPointer, arg.src_offset));
                  const std::int32_t dest = all_base + static_cast<std::int32_t>(arg.slot) * 8;
                  a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, dest), asmjit::x86::rax);
                  if (arg.fp && arg.slot < 4) {
                    const std::int32_t fdest = floats_base + static_cast<std::int32_t>(arg.slot) * 8;
                    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, fdest), asmjit::x86::rax);
                  }
                }

                a.mov(asmjit::x86::dword_ptr(
                          asmjit::x86::rsp,
                          kStructOffset +
                              static_cast<std::int32_t>(offsetof(runtime::NativeCallArgs, param_size_bytes))),
                      asmjit::Imm(static_cast<std::int32_t>(plan.host_slots) * 8));
                const std::int32_t return_kind =
                    plan.return_float ? (plan.return_size == 1 ? 1 : 2) : 0;
                a.mov(asmjit::x86::dword_ptr(
                          asmjit::x86::rsp,
                          kStructOffset +
                              static_cast<std::int32_t>(offsetof(runtime::NativeCallArgs, return_kind))),
                      asmjit::Imm(return_kind));
                bool fast_int_args = plan.host_slots <= 4;
                for (std::size_t i = 0; i < plan.arg_count; ++i)
                  fast_int_args = fast_int_args && !plan.args[i].fp;
                a.mov(asmjit::x86::dword_ptr(
                          asmjit::x86::rsp,
                          kStructOffset +
                              static_cast<std::int32_t>(offsetof(runtime::NativeCallArgs, fast_int_args))),
                      asmjit::Imm(fast_int_args ? 1 : 0));

                a.mov(asmjit::x86::rcx, reg::kRegs);
                a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(plan.target)));
                a.lea(asmjit::x86::r8, asmjit::x86::ptr(asmjit::x86::rsp, kStructOffset));
                call_native(reinterpret_cast<std::uintptr_t>(&runtime::CallNativeGuard));
                a.add(asmjit::x86::rsp, kFrameSize);
              }

              if (plan.return_handle) {
                a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffObjectRegister)),
                      asmjit::x86::rax);
              } else if (plan.return_size == 1) {
                // Covers 32-bit primitives and the float return already extracted from xmm0.
                a.mov(reg::kValueRegister.r32(), asmjit::x86::eax);
              } else {
                // Covers void, 64-bit primitives and the double return already extracted from xmm0.
                a.mov(reg::kValueRegister, asmjit::x86::rax);
              }

              a.add(reg::kStackPointer, plan.pop_dwords * 4);
              bail_if_engine_changed(next);

              emitter.ResetBlockGuards();
              block.emitted = true;
              count_translated(ins.opcode());
              pc = static_cast<std::uint32_t>(next);
              continue;
            }
          }
          // A call to a function registered by the application - every native, every method on a
          // registered type, every `log::` and every `array` operation a menu script makes. The SDK's
          // own JIT guide lists the instructions that set up a call among those "not meant to be
          // converted into native code", and that is right about the call itself: getting from the
          // argument block to the platform's calling convention is `CallSystemFunction` and, under it,
          // an assembly-level marshaller per architecture. Reproducing that would be writing the part
          // of the engine that is deliberately not portable, and getting it subtly wrong for one of
          // six thousand registered functions would be a wrong script result rather than a crash.
          //
          // So the call is not translated, and this is not that. What is translated is the *dispatch*
          // around it, which is what the guide's advice costs and what the shape of a compiled
          // function is decided by: without this, every call ends the block, and a realistic menu
          // script - a tick of native calls with a line of arithmetic between them - compiles into one
          // tiny block per native, each paying a prologue, an epilogue and two trips through the
          // interpreter's dispatch to do almost nothing. With it, the run stays native across the
          // call and only breaks where the interpreter might have stopped anyway.
          //
          // The three fields published first are what the engine reads rather than what it writes:
          // the arguments come off `stackPointer`, and `programPointer` is what an exception raised
          // inside the call uses to find the line it was raised on - which is why it points at this
          // instruction and not at the next one, exactly as the interpreter sets it. The frame
          // pointer is published for the same reason the interpreter publishes it on every
          // instruction that can re-enter the engine: the debug interface may read it.
          //
          // The break afterwards is `doProcessSuspend`, and it is worth being clear that it is a
          // *superset* of what the interpreter tests here. The interpreter only acts on this point
          // when a line callback is installed or a suspension is pending, and then only to check for a
          // suspension or an exception - but every path that raises either of those sets this same
          // field on its way out, including `SetInternalException` for a script exception raised from
          // inside the native, so testing it alone cannot miss one. The cost of the extra margin is
          // that a block ends at a call in the line-callback configuration, where it would have ended
          // at the next statement anyway.
          publish_registers(pc);

          // Call the engine's marshaller directly: ecx is the function id and rdx the context, which
          // regs->ctx publishes. The return value is the number of stack dwords the call consumed.
          a.mov(asmjit::x86::ecx, asmjit::Imm(static_cast<std::int32_t>(ins.integer())));
          a.mov(asmjit::x86::rdx, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
          call_native(reinterpret_cast<std::uintptr_t>(&AngelScript::CallSystemFunction));

          // Advance the byte stack pointer by the returned dword count and reload the cached value
          // register, which the engine writes the return value into.
          a.cdqe();
          a.lea(reg::kStackPointer, asmjit::x86::ptr(reg::kStackPointer, asmjit::x86::rax, 2));
          a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));

          bail_if_engine_changed(next);

          emitter.ResetBlockGuards();
          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_ALLOC) {
          // Object construction, and half of it is translated here. The instruction has two branches
          // that share nothing but the allocator: a script class is allocated, pre-initialised and then
          // has its *constructor* entered as a script function, which is a call like any other; a value
          // type is allocated, optionally has a registered constructor called on it as a system
          // function, and then has its address written into the variable the caller named.
          //
          // The first is the call shape for the third time, and it ends the block: the constructor's
          // frame is what the registers describe afterwards. The second does not - a registered
          // constructor is entered and left the way `asBC_CALLSYS` enters anything, so the run of
          // native code survives it.
          //
          // That second branch was refused for a while on the grounds that its tail could not be
          // written. The tail reads: if `doProcessSuspend` is set, suspend - unless the constructor
          // raised, in which case free the memory and null the variable instead. The first of those two
          // tests is against `asCContext::m_doSuspend`, private with no accessor, and the refusal
          // treated the pair as inseparable. It is not: the exception is published, as
          // `asIScriptContext::GetState`, and it is the half that does something irreversible. Freeing
          // an object the constructor never finished building is a wrong result; leaving a pending
          // suspension for the next instruction that checks one is a delay, and is the margin this
          // component already takes at every call. So the exception is handled exactly and the
          // suspension is left to the VM, which is where it was always going to be taken.
          const auto* object_type = reinterpret_cast<const AngelScript::asITypeInfo*>(ins.pointer());
          if (object_type != nullptr && (object_type->GetFlags() & AngelScript::asOBJ_SCRIPT_OBJECT) != 0) {
            // The instruction's own address, not the next one: the helper advances the context past the
            // allocation before it builds the constructor's frame, and that advanced value is what the
            // frame records as this one's resume point. Publishing it here and advancing it there is how
            // the interpreter's own handler is divided between the two.
            publish_registers(pc);

            a.mov(asmjit::x86::rcx, reg::kRegs);
            a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
            a.mov(asmjit::x86::r8, asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
            a.mov(asmjit::x86::r9d, asmjit::Imm(static_cast<std::int32_t>(ins.dwordAfterPointer())));
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::AllocateScriptObject));

            asmjit::Label hand_back = a.new_label();
            a.test(asmjit::x86::al, asmjit::x86::al);
            a.je(hand_back);
            call_handback_stubs.push_back(hand_back);

            a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
            a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));

            block.emitted = true;
            count_translated(ins.opcode());
            pc = static_cast<std::uint32_t>(next);
            continue;
          }

          if (object_type != nullptr) {
            // The same four arguments as the branch above, and the same first publication for the same
            // reason: the helper advances the context's program pointer past the instruction, and that
            // is the pointer every exit from here publishes.
            publish_registers(pc);

            a.mov(asmjit::x86::rcx, reg::kRegs);
            a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
            a.mov(asmjit::x86::r8, asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
            a.mov(asmjit::x86::r9d, asmjit::Imm(static_cast<std::int32_t>(ins.dwordAfterPointer())));
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::ConstructValueObject));

            // The helper pushed the object's address for the constructor to find as its `this` and
            // popped it again with the arguments, then popped the caller's destination slot: three
            // movements the native copy of the stack pointer is out of step with until it is reloaded.
            // The block goes on using the native copy, so that is the one that has to be corrected.
            a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
            a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));

            // One test covers both of the interpreter's, exactly as it does after a call: the
            // suspension this cannot see is the VM's to take at the next point it checks for one, and
            // the exception it can see has already had its memory freed by the helper - all that is
            // left of it is to stop here.
            bail_if_engine_changed(next);

            block.emitted = true;
            count_translated(ins.opcode());
            pc = static_cast<std::uint32_t>(next);
            continue;
          }
        }

        // The three instructions that manage an object's lifetime: the two that re-point a handle and
        // update the reference counts on both sides, and the one that releases it.
        //
        // They are translated because the engine publishes the routines they are made of rather than
        // only the bytecode that names them. `asIScriptEngine::ReleaseScriptObject` and
        // `AddRefScriptObject` are the exact two calls the interpreter's own handlers make - release
        // through the type's release behaviour, or the destructor and then the allocator's free - so
        // what is written out below is the addressing and the guards around them, and what is reused
        // is everything that knows how an object is laid out.
        //
        // That distinction is the whole reason these are in reach and the call instructions are not.
        // The behaviour table saying which function releases a given type is internal, and walking it
        // from here would mean a private header and a layout to track across SDK versions; asking the
        // engine to release an object needs neither, and is less code than the interpreter's handler
        // because the engine's entry points already contain its null and behaviour-presence tests. The
        // one thing that does become visible is the type's flags, which are published - so the
        // question the interpreter asks at run time, whether this type counts references at all, is
        // answered once, here, at compile time. A type that does not is a plain store.
        if (ins.opcode() == AngelScript::asBC_FREE) {
          const auto* object_type = reinterpret_cast<const AngelScript::asITypeInfo*>(ins.pointer());
          if (object_type == nullptr) {
            if (current_variant == 0)
            ++result.opcodes_unimplemented[static_cast<std::uint8_t>(ins.opcode())];
            emit_exit(pc);
            terminated = true;
            break;
          }

          // Everything the instruction does is inside a test for the variable being null. The whole
          // guard comes out as one compare against a slot the instruction names by frame offset, and
          // the slot is loaded before the test because the engine call needs the value anyway.
          const auto slot = asmjit::x86::qword_ptr(
              reg::kFramePointer, -ins.sword0() * static_cast<std::int32_t>(kDwordSize));
          const auto done = a.new_label();

          a.mov(asmjit::x86::r10, slot);
          a.test(asmjit::x86::r10, asmjit::x86::r10);
          a.je(done);

          const auto object_flags = object_type->GetFlags();
          if ((object_flags & AngelScript::asOBJ_SCRIPT_OBJECT) != 0 &&
              (object_flags & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) == 0) {
            // Fast path: another reference remains, so the engine's destructor and weakref checks are
            // not reached. The full Release stays in the helper when this is the last reference.
            bool simple_release = true;
            for (const auto* type = reinterpret_cast<const AngelScript::asCObjectType*>(object_type);
                 type != nullptr && simple_release; type = type->derivedFrom) {
              if ((type->flags & (AngelScript::asOBJ_GC | AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) != 0 ||
                  type->beh.destruct != 0) {
                simple_release = false;
                break;
              }
              for (AngelScript::asUINT pi = 0; pi < type->properties.GetLength(); ++pi) {
                const auto& prop_type = type->properties[pi]->type;
                if (prop_type.IsObject() || prop_type.IsFuncdef()) {
                  simple_release = false;
                  break;
                }
              }
            }
            asmjit::Label slow = a.new_label();
            asmjit::Label check_last = a.new_label();
            a.mov(asmjit::x86::ecx, asmjit::x86::dword_ptr(asmjit::x86::r10, kOffScriptObjectRefCount));
            a.cmp(asmjit::x86::ecx, 1);
            if (simple_release)
              a.jbe(check_last);
            else
              a.jbe(slow);
            a.and_(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffScriptObjectFlags),
                   static_cast<std::int32_t>(~kScriptObjectGcFlag & 0xFF));
            a.lock().sub(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffScriptObjectRefCount), 1);
            a.mov(slot, asmjit::Imm(0));
            a.jmp(done);

            if (simple_release) {
              a.bind(check_last);
              a.cmp(asmjit::x86::ecx, 1);
              a.jne(slow);
              a.cmp(asmjit::x86::qword_ptr(asmjit::x86::r10, kOffScriptObjectExtra), 0);
              a.jne(slow);
              a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r10, kOffScriptObjectObjType));
              a.mov(asmjit::x86::r11,
                    asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
              a.cmp(asmjit::x86::rax, asmjit::x86::r11);
              a.jne(slow);
              a.mov(asmjit::x86::rcx, asmjit::x86::r10);
              a.mov(asmjit::x86::rdx, asmjit::x86::r11);
              call_native(reinterpret_cast<std::uintptr_t>(&runtime::ReleaseSimpleScriptObject));
              a.mov(slot, asmjit::Imm(0));
              a.jmp(done);
            }

            a.bind(slow);
            publish_registers(pc);
            a.mov(asmjit::x86::rcx, asmjit::x86::r10);
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::ReleaseScriptHandle));
            a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
            a.mov(slot, asmjit::Imm(0));
            bail_if_engine_changed(next);
          } else {
            publish_registers(pc);
            a.mov(asmjit::x86::rcx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
            a.mov(asmjit::x86::rdx, asmjit::x86::r10);
            a.mov(asmjit::x86::r8, asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object_type))));
            call_native(reinterpret_cast<std::uintptr_t>(&runtime::ReleaseObject));
            a.mov(reg::kValueRegister, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
            a.mov(slot, asmjit::Imm(0));
            bail_if_engine_changed(next);
          }

          a.bind(done);

          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_FuncPtr && next < length && find_block(next) == nullptr) {
          const Instruction r1(blob + next);
          const auto r1_size = r1.size();
          const std::int64_t off2 = next + r1_size;
          const auto* engine_obj = reinterpret_cast<const AngelScript::asCScriptEngine*>(engine_address);
          const auto* func_type =
              reinterpret_cast<const AngelScript::asITypeInfo*>(&engine_obj->functionBehaviours);
          if (r1.opcode() == AngelScript::asBC_RefCpyV && r1_size != 0 &&
              reinterpret_cast<const AngelScript::asITypeInfo*>(r1.pointer()) == func_type &&
              off2 < length && find_block(off2) == nullptr) {
            const Instruction pop1(blob + off2);
            const auto pop1_size = pop1.size();
            const std::int64_t off3 = off2 + pop1_size;
            if (pop1.opcode() == AngelScript::asBC_PopPtr && pop1_size != 0 &&
                off3 < length && find_block(off3) == nullptr) {
              const Instruction psh(blob + off3);
              const auto psh_size = psh.size();
              const std::int64_t off4 = off3 + psh_size;
              const int temp = r1.var0();
              if (psh.opcode() == AngelScript::asBC_PshVPtr && psh_size != 0 && psh.var0() == temp &&
                  off4 < length && find_block(off4) == nullptr) {
                const Instruction r2(blob + off4);
                const auto r2_size = r2.size();
                const std::int64_t off5 = off4 + r2_size;
                if (r2.opcode() == AngelScript::asBC_RefCpyV && r2_size != 0 &&
                    reinterpret_cast<const AngelScript::asITypeInfo*>(r2.pointer()) == func_type &&
                    r2.var0() != temp && off5 < length && find_block(off5) == nullptr) {
                  const Instruction free_ins(blob + off5);
                  const auto free_size = free_ins.size();
                  const std::int64_t off6 = off5 + free_size;
                  const int dest = r2.var0();
                  if (free_ins.opcode() == AngelScript::asBC_FREE && free_size != 0 &&
                      free_ins.var0() == temp &&
                      reinterpret_cast<const AngelScript::asITypeInfo*>(free_ins.pointer()) == func_type &&
                      off6 < length && find_block(off6) == nullptr) {
                    const Instruction pop2(blob + off6);
                    const auto pop2_size = pop2.size();
                    const std::int64_t after_all = off6 + pop2_size;
                    if (pop2.opcode() == AngelScript::asBC_PopPtr && pop2_size != 0 &&
                        after_all <= length) {
                      a.lea(asmjit::x86::r10,
                            asmjit::x86::ptr(reg::kFramePointer,
                                             -dest * static_cast<std::int32_t>(kDwordSize)));
                      a.mov(asmjit::x86::r11, asmjit::Imm(static_cast<std::uint64_t>(ins.pointer())));
                      asmjit::Label slow = a.new_label();
                      asmjit::Label release_done = a.new_label();
                      asmjit::Label addref_done = a.new_label();
                      asmjit::Label done = a.new_label();
                      a.mov(asmjit::x86::rax, asmjit::x86::qword_ptr(asmjit::x86::r10));
                      a.test(asmjit::x86::rax, asmjit::x86::rax);
                      a.jz(release_done);
                      a.mov(asmjit::x86::ecx,
                            asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptFunctionExternalRef));
                      a.cmp(asmjit::x86::ecx, 1);
                      a.jbe(slow);
                      a.mov(asmjit::x86::byte_ptr(asmjit::x86::rax, kOffScriptFunctionGcFlag), 0);
                      a.lock().sub(asmjit::x86::dword_ptr(asmjit::x86::rax, kOffScriptFunctionExternalRef), 1);
                      a.bind(release_done);
                      a.test(asmjit::x86::r11, asmjit::x86::r11);
                      a.jz(addref_done);
                      a.mov(asmjit::x86::byte_ptr(asmjit::x86::r11, kOffScriptFunctionGcFlag), 0);
                      a.lock().add(asmjit::x86::dword_ptr(asmjit::x86::r11, kOffScriptFunctionExternalRef), 1);
                      a.bind(addref_done);
                      a.mov(asmjit::x86::qword_ptr(asmjit::x86::r10), asmjit::x86::r11);
                      a.jmp(done);

                      a.bind(slow);
                      publish_registers(off4);
                      a.mov(asmjit::x86::rcx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
                      a.mov(asmjit::x86::rdx, asmjit::x86::r10);
                      a.mov(asmjit::x86::r8, asmjit::x86::r11);
                      a.mov(asmjit::x86::r9,
                            asmjit::Imm(static_cast<std::uint64_t>(
                                reinterpret_cast<std::uintptr_t>(func_type))));
                      call_native(reinterpret_cast<std::uintptr_t>(&runtime::AssignHandle));
                      a.mov(reg::kValueRegister,
                            asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
                      bail_if_engine_changed(after_all);
                      a.bind(done);

                      block.emitted = true;
                      count_translated(ins.opcode());
                      count_translated(r1.opcode());
                      count_translated(pop1.opcode());
                      count_translated(psh.opcode());
                      count_translated(r2.opcode());
                      count_translated(free_ins.opcode());
                      count_translated(pop2.opcode());
                      pc = static_cast<std::uint32_t>(after_all);
                      continue;
                    }
                  }
                }
              }
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_REFCPY || ins.opcode() == AngelScript::asBC_RefCpyV) {
          const auto* object_type = reinterpret_cast<const AngelScript::asITypeInfo*>(ins.pointer());
          if (object_type == nullptr) {
            if (current_variant == 0)
            ++result.opcodes_unimplemented[static_cast<std::uint8_t>(ins.opcode())];
            emit_exit(pc);
            terminated = true;
            break;
          }

          // Where the handle being written lives, which is the whole of the difference between the
          // two instructions: `asBC_REFCPY` pops the address of the destination off the stack, while
          // `asBC_RefCpyV` names it as a frame variable and leaves the stack alone. The source is on
          // top of the stack in both, and neither pops it - the compiler leaves it there for whatever
          // consumes it next, and advancing past it here would corrupt the frame.
          if (ins.opcode() == AngelScript::asBC_REFCPY) {
            a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kStackPointer));
            a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(reg::kStackPointer, static_cast<std::int32_t>(kPtrSize)));
            a.add(reg::kStackPointer, static_cast<std::int32_t>(kPtrSize));
          } else {
            a.lea(asmjit::x86::r10,
                  asmjit::x86::ptr(reg::kFramePointer, -ins.sword0() * static_cast<std::int32_t>(kDwordSize)));
            a.mov(asmjit::x86::r11, asmjit::x86::qword_ptr(reg::kStackPointer));
          }

          emit_handle_refcopy_update(object_type, pc, next);
          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_Cast) {
          // The reference cast, and the last instruction this component refused on the grounds that
          // its operand was layout. That ground was wrong - the object's type, the type id's
          // resolution, the interface and inheritance tests and the reference count are all published -
          // and the paragraph it used to be refused under is gone from the emitter's list. What is
          // left of it is the cost, which is real and is why this is a call rather than an inline
          // sequence: the reference count arrives through the type's addref *behaviour*, which for a
          // script class is a generic thunk, where the interpreter increments directly.
          //
          // What the translation removes is the dispatch and the register traffic around it. The
          // handler publishes nothing - this is one of the few instructions that re-enters nothing and
          // can raise nothing - so the two publications here exist for the helper's sake rather than
          // the engine's: the operand is read through the *published* stack pointer, because compiled
          // code keeps that in a register and the helper has only the register block.
          //
          // The exit is a plain fall-through rather than an epilogue, because nothing here can suspend
          // or throw: the interpreter's handler has no `doProcessSuspend` test either, and the addref
          // of a script object is the engine's own thunk rather than anything a script registered. That
          // is the one place the shape differs from the calls above, which end their blocks because the
          // registers afterwards describe a frame that is not this one.
          publish_registers(pc);

          const auto* target_type = reinterpret_cast<AngelScript::asIScriptEngine*>(engine_address)
                                        ->GetTypeInfoById(static_cast<int>(ins.dword()));
          a.mov(asmjit::x86::rcx, reg::kRegs);
          a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
          a.mov(asmjit::x86::r8, asmjit::Imm(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(target_type))));
          call_native(reinterpret_cast<std::uintptr_t>(&runtime::CastHandle));

          // The helper advanced the published stack pointer past the slot it read the operand from, so
          // the native copy has to be reloaded - the block goes on using that one, and it is now one
          // slot further along than it was.
          a.mov(reg::kStackPointer, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));

          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_SUSPEND) {
          if (variant == 1) {
            block.emitted = true;
            count_translated(ins.opcode());
            pc = static_cast<std::uint32_t>(next);
            continue;
          }
          // Fast path: doProcessSuspend is clear, so there is nothing to service. The slow path is
          // out of line and runs the same sequence the interpreter's SUSPEND handler does: publish
          // the current position, call the line callback if one is installed, and suspend at the next
          // instruction if a suspension was requested. Continuing natively afterwards is what keeps
          // line-callback runs from paying a full interpreter round trip per statement.
          asmjit::Label slow = a.new_label();
          asmjit::Label resume = a.new_label();
          a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
          a.jne(slow);
          a.bind(resume);
          suspend_check_stubs.push_back({slow, resume, static_cast<std::uint32_t>(pc),
                                         static_cast<std::uint32_t>(next)});

          block.emitted = true;
          count_translated(ins.opcode());
          pc = static_cast<std::uint32_t>(next);
          continue;
        }

        if (ins.opcode() == AngelScript::asBC_JMP) {
          emit_transfer(next + ins.displacement(), true);
          block.emitted = true;
          count_translated(ins.opcode());
          terminated = true;
          break;
        }

        if (ins.opcode() == AngelScript::asBC_JMPP) {
          // A `switch`. The selector is a small integer read out of a variable, and the "table" is
          // not a table at all: it is a run of `asBC_JMP` instructions immediately following, two
          // `asDWORD`s each, which the interpreter indexes into by adding the selector to its own
          // program counter. The compiler emits a range check before every one of these, so the
          // selector is in range whenever the interpreter reaches one.
          //
          // It compiles to a compare chain rather than to an indirect jump through a relocated
          // table, which is the other obvious translation and is not worth what it costs. asmjit
          // embeds an address only as an offset from the position that embeds it, so the indirect
          // form needs the table's own address, a scaled load, an add back and the jump - four
          // instructions before anything is dispatched - against one compare per case here, for the
          // single-digit case counts these scripts contain. The chain is also the form that cannot
          // go wrong at the one point the interpreter itself leaves undefined: an out-of-range
          // selector, which a table jump would turn into a jump to an arbitrary address.
          {
            const PromotedVar* selector = nullptr;
            for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
              if (abi.promoted[pi].var == ins.var0()) {
                selector = &abi.promoted[pi];
                break;
              }
            }
            if (selector != nullptr && !selector->is_xmm)
              a.mov(asmjit::x86::eax, selector->reg.r32());
            else if (selector != nullptr)
              a.movd(asmjit::x86::eax, selector->vec);
            else
              a.mov(asmjit::x86::eax,
                    asmjit::x86::dword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize)));
          }

          std::uint32_t cursor = static_cast<std::uint32_t>(next);
          std::int32_t selector = 0;

          while (cursor + 1 < length) {
            const Instruction entry(blob + cursor);
            if (entry.opcode() != AngelScript::asBC_JMP)
              break;

            const auto entry_size = static_cast<std::uint32_t>(entry.size());
            if (entry_size == 0 || cursor + entry_size > length)
              break;

            // The next case is tested by falling past this one, which is why the test is inverted:
            // the transfer that follows always ends in a jump or a return, so execution reaches the
            // label below it only when the selector did not match.
            asmjit::Label next_case = a.new_label();
            a.cmp(asmjit::x86::eax, selector);
            a.jne(next_case);
            // Not the end of the block: the next case's test, and eventually the fall-through past the
            // whole run, are emitted after this.
            emit_transfer(static_cast<std::int64_t>(cursor) + entry_size + entry.displacement(), false);
            a.bind(next_case);

            // Counted as translated even though no jump of its own is emitted: the transfer above is
            // this entry, and the dispatcher's compare chain is what the interpreter's indexing
            // arithmetic would have done. Leaving it uncounted would report every switch as having
            // one untranslated jump per case, which is the shape of a diagnostic that is wrong
            // rather than merely unflattering.
            count_translated(entry.opcode());

            ++selector;
            cursor += entry_size;
          }

          // Past the end of the run is a selector the compiler should never have produced, because
          // it range-checks first. Handing the instruction back is still the right answer rather
          // than falling out of the chain: the interpreter's own behaviour here is to add the
          // selector to its program counter and jump wherever that lands, and re-running the
          // instruction is the only way to reproduce a rule that has no rule.
          emit_exit(pc);

          block.emitted = true;
          count_translated(ins.opcode());
          terminated = true;
          break;
        }

        if (ins.opcode() == AngelScript::asBC_CpyRtoV4 && next < length && find_block(next) == nullptr) {
          const Instruction not_ins(blob + next);
          const auto not_size = not_ins.size();
          const std::int64_t off_not = next;
          const std::int64_t off_cpyv = off_not + not_size;
          if (not_ins.opcode() == AngelScript::asBC_NOT && not_size != 0 &&
              not_ins.var0() == ins.var0() && off_cpyv < length && find_block(off_cpyv) == nullptr) {
            const Instruction cpyv(blob + off_cpyv);
            const auto cpyv_size = cpyv.size();
            const std::int64_t off_branch = off_cpyv + cpyv_size;
            if (cpyv.opcode() == AngelScript::asBC_CpyVtoR4 && cpyv_size != 0 &&
                cpyv.var0() == ins.var0() && off_branch < length && find_block(off_branch) == nullptr) {
              const Instruction branch(blob + off_branch);
              const auto branch_size = branch.size();
              if ((branch.opcode() == AngelScript::asBC_JLowZ || branch.opcode() == AngelScript::asBC_JLowNZ ||
                   branch.opcode() == AngelScript::asBC_JZ || branch.opcode() == AngelScript::asBC_JNZ) &&
                  branch_size != 0 && off_branch + branch_size <= length) {
                const std::int64_t after_branch = off_branch + branch_size;
                const std::int64_t target_dwords = after_branch + branch.displacement();
                a.test(reg::kValueRegister.r8(), reg::kValueRegister.r8());
                a.sete(asmjit::x86::al);
                a.movzx(reg::kValueRegister.r32(), asmjit::x86::al);
                const PromotedVar* promoted = nullptr;
                for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
                  if (abi.promoted[pi].var == ins.var0()) {
                    promoted = &abi.promoted[pi];
                    break;
                  }
                }
                if (promoted != nullptr && !promoted->is_xmm)
                  a.mov(promoted->reg.r32(), reg::kValueRegister.r32());
                else if (promoted != nullptr)
                  a.movd(promoted->vec, reg::kValueRegister.r32());
                else
                  a.mov(asmjit::x86::dword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize)),
                        reg::kValueRegister.r32());
                const bool jump_if_zero = branch.opcode() == AngelScript::asBC_JLowZ || branch.opcode() == AngelScript::asBC_JZ;
                a.test(reg::kValueRegister.r8(), reg::kValueRegister.r8());
                emit_conditional_transfer(target_dwords, after_branch, [&](const asmjit::Label& destination) {
                  if (jump_if_zero)
                    a.je(destination);
                  else
                    a.jne(destination);
                });
                block.emitted = true;
                count_translated(ins.opcode());
                count_translated(not_ins.opcode());
                count_translated(cpyv.opcode());
                count_translated(branch.opcode());
                terminated = true;
                break;
              }
            }
          }
        }

        if (IsConditionalBranch(ins.opcode())) {
          // Two exits and one branch: the test goes to whichever of the two paths is not the one the
          // code after it falls into, and each path pays one transfer. This is the shape a condition is
          // compiled for, since the alternative - a test per path - costs a second branch on the path
          // that is taken, which is the path a loop takes on every iteration.
          const auto source = previous_left_value_flags ? BranchSource::Flags : BranchSource::ValueRegister;
          const auto target_dwords = next + ins.displacement();
          emit_conditional_transfer(target_dwords, next, [&](const asmjit::Label& destination) {
            EmitBranch(a, abi, ins.opcode(), source, destination);
          });

          block.emitted = true;
          count_translated(ins.opcode());
          terminated = true;
          break;
        }

        // Constant folding of an immediately preceding SetV4/SetV8 into the next instruction. The
        // bytecode compiler materializes shift counts and some immediates into a temporary because
        // the instruction set has no immediate shift form; folding them here removes the store and
        // the count load without touching the original bytecode layout.
        if ((ins.opcode() == AngelScript::asBC_SetV4 || ins.opcode() == AngelScript::asBC_SetV8) &&
            next < length && find_block(next) == nullptr) {
          const Instruction follower(blob + next);
          const auto follower_size = follower.size();
          if (follower_size != 0 && next + follower_size <= length) {
            const bool is_wide_set = ins.opcode() == AngelScript::asBC_SetV8;
            bool folded = false;
            if (!is_wide_set && ins.opcode() == AngelScript::asBC_SetV4) {
              if ((follower.opcode() == AngelScript::asBC_BSLL ||
                   follower.opcode() == AngelScript::asBC_BSRL ||
                   follower.opcode() == AngelScript::asBC_BSRA) &&
                  follower.var2() == ins.var0()) {
                if (follower.var0() != ins.var0())
                  emitter.FoldStore32(ins.var0(), ins.dword());
                unsigned id = asmjit::x86::Inst::kIdShl;
                if (follower.opcode() == AngelScript::asBC_BSRL)
                  id = asmjit::x86::Inst::kIdShr;
                else if (follower.opcode() == AngelScript::asBC_BSRA)
                  id = asmjit::x86::Inst::kIdSar;
                emitter.FoldShift32(id, follower.var0(), follower.var1(),
                                    static_cast<std::int32_t>(ins.dword()));
                folded = true;
              } else if ((follower.opcode() == AngelScript::asBC_BSLL64 ||
                          follower.opcode() == AngelScript::asBC_BSRL64 ||
                          follower.opcode() == AngelScript::asBC_BSRA64) &&
                         follower.var2() == ins.var0()) {
                if (follower.var0() != ins.var0())
                  emitter.FoldStore32(ins.var0(), ins.dword());
                unsigned id = asmjit::x86::Inst::kIdShl;
                if (follower.opcode() == AngelScript::asBC_BSRL64)
                  id = asmjit::x86::Inst::kIdShr;
                else if (follower.opcode() == AngelScript::asBC_BSRA64)
                  id = asmjit::x86::Inst::kIdSar;
                emitter.FoldShift64(id, follower.var0(), follower.var1(),
                                    static_cast<std::int32_t>(ins.dword() & 63));
                folded = true;
              } else if ((follower.opcode() == AngelScript::asBC_ADDIi ||
                          follower.opcode() == AngelScript::asBC_SUBIi ||
                          follower.opcode() == AngelScript::asBC_MULIi) &&
                         follower.var1() == ins.var0()) {
                std::uint32_t folded_value = ins.dword();
                const auto constant = static_cast<std::uint32_t>(follower.integerAfterWords());
                if (follower.opcode() == AngelScript::asBC_ADDIi)
                  folded_value += constant;
                else if (follower.opcode() == AngelScript::asBC_SUBIi)
                  folded_value -= constant;
                else
                  folded_value *= constant;
                if (follower.var0() != ins.var0())
                  emitter.FoldStore32(ins.var0(), ins.dword());
                emitter.FoldStore32(follower.var0(), folded_value);
                folded = true;
              } else if ((follower.opcode() == AngelScript::asBC_NEGi ||
                          follower.opcode() == AngelScript::asBC_BNOT) &&
                         follower.var0() == ins.var0()) {
                const std::uint32_t value = follower.opcode() == AngelScript::asBC_NEGi ? 0u - ins.dword()
                                                                                         : ~ins.dword();
                emitter.FoldStore32(ins.var0(), value);
                folded = true;
              } else if (follower.opcode() == AngelScript::asBC_BAND ||
                         follower.opcode() == AngelScript::asBC_BOR ||
                         follower.opcode() == AngelScript::asBC_BXOR) {
                std::int32_t operand = 0;
                bool has_constant_operand = false;
                if (follower.var1() == ins.var0()) {
                  operand = follower.var2();
                  has_constant_operand = true;
                } else if (follower.var2() == ins.var0()) {
                  operand = follower.var1();
                  has_constant_operand = true;
                }
                if (has_constant_operand) {
                  const bool skip_set = follower.var0() == ins.var0() && operand != ins.var0();
                  if (!skip_set)
                    emitter.FoldStore32(ins.var0(), ins.dword());
                  unsigned id = asmjit::x86::Inst::kIdAnd;
                  if (follower.opcode() == AngelScript::asBC_BOR)
                    id = asmjit::x86::Inst::kIdOr;
                  else if (follower.opcode() == AngelScript::asBC_BXOR)
                    id = asmjit::x86::Inst::kIdXor;
                  emitter.FoldBitwise32(id, follower.var0(), operand, ins.dword());
                  folded = true;
                }
              } else if ((follower.opcode() == AngelScript::asBC_DIVi ||
                          follower.opcode() == AngelScript::asBC_MODi ||
                          follower.opcode() == AngelScript::asBC_DIVu ||
                          follower.opcode() == AngelScript::asBC_MODu) &&
                         follower.var2() == ins.var0()) {
                const bool signed_op = follower.opcode() == AngelScript::asBC_DIVi ||
                                       follower.opcode() == AngelScript::asBC_MODi;
                const bool rem = follower.opcode() == AngelScript::asBC_MODi ||
                                 follower.opcode() == AngelScript::asBC_MODu;
                const std::uint32_t divisor = ins.dword();
                if (divisor != 0 && !(signed_op && divisor == 0xFFFFFFFFu)) {
                  const bool skip_set =
                      follower.var0() == ins.var0() && follower.var1() != ins.var0();
                  if (!skip_set)
                    emitter.FoldStore32(ins.var0(), ins.dword());
                  emitter.EmitConstantDivMod32(follower.var0(), follower.var1(), divisor, signed_op, rem);
                  folded = true;
                }
              } else if ((follower.opcode() == AngelScript::asBC_DIVf ||
                          follower.opcode() == AngelScript::asBC_MODf) &&
                         follower.var2() == ins.var0()) {
                const std::uint32_t bits = ins.dword();
                const bool divisor_is_zero = (bits & 0x7FFFFFFFu) == 0;
                if (!divisor_is_zero) {
                  const bool skip_set = follower.var0() == ins.var0() && follower.var1() != ins.var0();
                  if (!skip_set)
                    emitter.FoldStore32(ins.var0(), bits);
                  if (follower.opcode() == AngelScript::asBC_DIVf)
                    emitter.FoldFloatBinary32(asmjit::x86::Inst::kIdDivss, follower.var0(), follower.var1(),
                                              follower.var2(), bits, true, false);
                  else
                    emitter.FoldConstantModulus32(follower.var0(), follower.var1(), bits);
                  folded = true;
                }
              }
            } else if (is_wide_set) {
              if ((follower.opcode() == AngelScript::asBC_BSLL64 ||
                   follower.opcode() == AngelScript::asBC_BSRL64 ||
                   follower.opcode() == AngelScript::asBC_BSRA64) &&
                  follower.var2() == ins.var0()) {
                if (follower.var0() != ins.var0())
                  emitter.FoldStore64(ins.var0(), ins.qword());
                unsigned id = asmjit::x86::Inst::kIdShl;
                if (follower.opcode() == AngelScript::asBC_BSRL64)
                  id = asmjit::x86::Inst::kIdShr;
                else if (follower.opcode() == AngelScript::asBC_BSRA64)
                  id = asmjit::x86::Inst::kIdSar;
                emitter.FoldShift64(id, follower.var0(), follower.var1(),
                                    static_cast<std::int32_t>(ins.qword() & 63));
                folded = true;
              } else if (follower.opcode() == AngelScript::asBC_ADDi64 ||
                         follower.opcode() == AngelScript::asBC_SUBi64) {
                const bool is_add = follower.opcode() == AngelScript::asBC_ADDi64;
                const bool lhs_const = follower.var1() == ins.var0();
                const bool rhs_const = follower.var2() == ins.var0();
                if (rhs_const != lhs_const) {
                  const std::int32_t other = rhs_const ? follower.var1() : follower.var2();
                  if (is_add || rhs_const) {
                    if (follower.var0() != ins.var0())
                      emitter.FoldStore64(ins.var0(), ins.qword());
                    emitter.FoldAddSubImmediate64(follower.var0(), other,
                                                  static_cast<std::int64_t>(ins.qword()), is_add);
                    folded = true;
                  }
                }
              } else if ((follower.opcode() == AngelScript::asBC_NEGi64 ||
                          follower.opcode() == AngelScript::asBC_BNOT64) &&
                         follower.var0() == ins.var0()) {
                const std::uint64_t value =
                    follower.opcode() == AngelScript::asBC_NEGi64 ? 0ull - ins.qword() : ~ins.qword();
                emitter.FoldStore64(ins.var0(), value);
                folded = true;
              } else if (follower.opcode() == AngelScript::asBC_NEGd && follower.var0() == ins.var0()) {
                emitter.FoldStore64(ins.var0(), ins.qword() ^ 0x8000000000000000ull);
                folded = true;
              } else if (follower.opcode() == AngelScript::asBC_MULi64) {
                std::int32_t operand = 0;
                bool has_constant_operand = false;
                if (follower.var1() == ins.var0()) {
                  operand = follower.var2();
                  has_constant_operand = true;
                } else if (follower.var2() == ins.var0()) {
                  operand = follower.var1();
                  has_constant_operand = true;
                }
                if (has_constant_operand && operand != ins.var0()) {
                  const bool skip_set = follower.var0() == ins.var0();
                  if (!skip_set)
                    emitter.FoldStore64(ins.var0(), ins.qword());
                  emitter.FoldMultiplyImmediate64(follower.var0(), operand, ins.qword());
                  folded = true;
                }
              } else if (follower.opcode() == AngelScript::asBC_BAND64 ||
                         follower.opcode() == AngelScript::asBC_BOR64 ||
                         follower.opcode() == AngelScript::asBC_BXOR64) {
                std::int32_t operand = 0;
                bool has_constant_operand = false;
                if (follower.var1() == ins.var0()) {
                  operand = follower.var2();
                  has_constant_operand = true;
                } else if (follower.var2() == ins.var0()) {
                  operand = follower.var1();
                  has_constant_operand = true;
                }
                if (has_constant_operand) {
                  const bool skip_set = follower.var0() == ins.var0() && operand != ins.var0();
                  if (!skip_set)
                    emitter.FoldStore64(ins.var0(), ins.qword());
                  unsigned id = asmjit::x86::Inst::kIdAnd;
                  if (follower.opcode() == AngelScript::asBC_BOR64)
                    id = asmjit::x86::Inst::kIdOr;
                  else if (follower.opcode() == AngelScript::asBC_BXOR64)
                    id = asmjit::x86::Inst::kIdXor;
                  emitter.FoldBitwise64(id, follower.var0(), operand, ins.qword());
                  folded = true;
                }
              } else if ((follower.opcode() == AngelScript::asBC_DIVi64 ||
                          follower.opcode() == AngelScript::asBC_MODi64 ||
                          follower.opcode() == AngelScript::asBC_DIVu64 ||
                          follower.opcode() == AngelScript::asBC_MODu64) &&
                         follower.var2() == ins.var0()) {
                const bool signed_op = follower.opcode() == AngelScript::asBC_DIVi64 ||
                                       follower.opcode() == AngelScript::asBC_MODi64;
                const bool rem = follower.opcode() == AngelScript::asBC_MODi64 ||
                                 follower.opcode() == AngelScript::asBC_MODu64;
                const std::uint64_t divisor = ins.qword();
                if (divisor != 0 && !(signed_op && divisor == ~0ull)) {
                  const bool skip_set =
                      follower.var0() == ins.var0() && follower.var1() != ins.var0();
                  if (!skip_set)
                    emitter.FoldStore64(ins.var0(), ins.qword());
                  emitter.EmitConstantDivMod64(follower.var0(), follower.var1(), divisor, signed_op, rem);
                  folded = true;
                }
              } else if (follower.opcode() == AngelScript::asBC_ADDd ||
                         follower.opcode() == AngelScript::asBC_SUBd ||
                         follower.opcode() == AngelScript::asBC_MULd ||
                         follower.opcode() == AngelScript::asBC_DIVd ||
                         follower.opcode() == AngelScript::asBC_MODd) {
                const bool lhs_const = follower.var1() == ins.var0();
                const bool rhs_const = follower.var2() == ins.var0();
                const bool both_const = lhs_const && rhs_const;
                const std::uint64_t bits = ins.qword();
                if (!both_const && (lhs_const || rhs_const)) {
                  const auto opcode = follower.opcode();
                  if (opcode == AngelScript::asBC_MODd || opcode == AngelScript::asBC_DIVd) {
                    if (rhs_const && (bits & 0x7FFFFFFFFFFFFFFFull) != 0) {
                      const bool skip_set = follower.var0() == ins.var0() && follower.var1() != ins.var0();
                      if (!skip_set)
                        emitter.FoldStore64(ins.var0(), bits);
                      if (opcode == AngelScript::asBC_DIVd)
                        emitter.FoldFloatBinary64(asmjit::x86::Inst::kIdDivsd, follower.var0(), follower.var1(),
                                                  follower.var2(), bits, true, false);
                      else
                        emitter.FoldConstantModulus64(follower.var0(), follower.var1(), bits);
                      folded = true;
                    }
                  } else {
                    unsigned id = asmjit::x86::Inst::kIdAddsd;
                    bool commutative = true;
                    if (opcode == AngelScript::asBC_SUBd) {
                      id = asmjit::x86::Inst::kIdSubsd;
                      commutative = false;
                    } else if (opcode == AngelScript::asBC_MULd) {
                      id = asmjit::x86::Inst::kIdMulsd;
                    }
                    const std::int32_t other = rhs_const ? follower.var1() : follower.var2();
                    const bool skip_set = follower.var0() == ins.var0() && other != ins.var0();
                    if (!skip_set)
                      emitter.FoldStore64(ins.var0(), bits);
                    emitter.FoldFloatBinary64(id, follower.var0(), follower.var1(), follower.var2(), bits,
                                              rhs_const, commutative);
                    folded = true;
                  }
                }
              }
            }
            if (folded) {
              block.emitted = true;
              count_translated(ins.opcode());
              count_translated(follower.opcode());
              pc = static_cast<std::uint32_t>(next + follower_size);
              continue;
            }
          }
        }

        // A comparison whose -1/0/1 result is immediately converted to a boolean does not need the
        // intermediate value materialised.
        if (IsFusibleCompare(ins.opcode()) && ins.opcode() != AngelScript::asBC_CMPf &&
            ins.opcode() != AngelScript::asBC_CMPd && ins.opcode() != AngelScript::asBC_CMPIf &&
            next < length && find_block(next) == nullptr) {
          const Instruction test(blob + next);
          const auto test_size = test.size();
          if (IsBoolTestOpcode(test.opcode()) && test_size != 0 && next + test_size <= length) {
            const std::int64_t after_test = next + test_size;
            if (after_test < length && find_block(after_test) == nullptr) {
              const Instruction store(blob + after_test);
              const auto store_size = store.size();
              if (store.opcode() == AngelScript::asBC_CpyRtoV4 && store_size != 0 &&
                  after_test + store_size <= length &&
                  !ValueRegisterLiveAt(value_register_liveness, after_test + store_size, length)) {
                const PromotedVar* promoted = nullptr;
                for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
                  if (abi.promoted[pi].var == store.var0()) {
                    promoted = &abi.promoted[pi];
                    break;
                  }
                }
                if (promoted != nullptr && !promoted->is_xmm) {
                  EmitDirectCompareBool(a, abi, ins, test.opcode(), promoted->reg.r32());
                } else {
                  EmitDirectCompareBool(a, abi, ins, test.opcode(), asmjit::x86::eax);
                  if (promoted != nullptr)
                    a.movd(promoted->vec, asmjit::x86::eax);
                  else
                    a.mov(asmjit::x86::dword_ptr(abi.fp, -store.var0() * static_cast<std::int32_t>(kDwordSize)),
                          asmjit::x86::eax);
                }
                block.emitted = true;
                count_translated(ins.opcode());
                count_translated(test.opcode());
                count_translated(store.opcode());
                pc = static_cast<std::uint32_t>(after_test + store_size);
                continue;
              }
            }
            EmitDirectCompareBool(a, abi, ins, test.opcode(), reg::kValueRegister.r32());
            block.emitted = true;
            count_translated(ins.opcode());
            count_translated(test.opcode());
            pc = static_cast<std::uint32_t>(after_test);
            continue;
          }
        }

        // A comparison immediately followed by the conditional branch that tests it needs neither the
        // -1/0/1 materialisation nor the value-register store when nothing past the branch reads it.
        if (IsFusibleCompare(ins.opcode()) && next < length &&
            find_block(next) == nullptr) {
          const Instruction branch(blob + next);
          const auto branch_size = branch.size();
          if (IsConditionalBranch(branch.opcode()) && branch_size != 0 && next + branch_size <= length) {
            const std::int64_t after_branch = next + branch_size;
            const std::int64_t target_dwords = after_branch + branch.displacement();
            if (!ValueRegisterLiveAt(value_register_liveness, target_dwords, length) &&
                !ValueRegisterLiveAt(value_register_liveness, after_branch, length)) {
              const auto relation = RelationTestedBy(branch.opcode());
              if (IsFloatCompare(ins.opcode())) {
                EmitDirectFloatCompare(a, abi, ins, &constant_pool);
                emit_conditional_transfer(target_dwords, after_branch, [&](const asmjit::Label& destination) {
                  EmitDirectFloatRelation(a, relation, destination);
                });
              } else {
                EmitDirectCompare(a, abi, ins);
                const bool unsigned_compare = IsUnsignedCompare(ins.opcode());
                emit_conditional_transfer(target_dwords, after_branch, [&](const asmjit::Label& destination) {
                  EmitDirectRelation(a, relation, unsigned_compare, destination);
                });
              }

              block.emitted = true;
              count_translated(ins.opcode());
              count_translated(branch.opcode());
              terminated = true;
              break;
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_LdGRdR4 && next < length && find_block(next) == nullptr) {
          const Instruction alu(blob + next);
          const auto alu_size = alu.size();
          const std::int64_t after_alu = next + alu_size;
          // Include the LdGRdR4 at `pc` and the immediate ALU at `next`, plus the WRTV4 at after_alu.
          const bool supported_alu = alu.opcode() == AngelScript::asBC_ADDIi ||
                                     alu.opcode() == AngelScript::asBC_SUBIi ||
                                     alu.opcode() == AngelScript::asBC_MULIi ||
                                     alu.opcode() == AngelScript::asBC_ADDIf ||
                                     alu.opcode() == AngelScript::asBC_SUBIf ||
                                     alu.opcode() == AngelScript::asBC_MULIf;
          if (supported_alu && alu_size != 0 && after_alu < length && find_block(after_alu) == nullptr &&
              alu.var0() == ins.var0() && alu.var1() == ins.var0()) {
            const Instruction write(blob + after_alu);
            const auto write_size = write.size();
            if (write.opcode() == AngelScript::asBC_WRTV4 && write_size != 0 &&
                write.var0() == ins.var0() && after_alu + write_size <= length) {
              std::uint32_t imm_bits = 0;
              if (alu.opcode() == AngelScript::asBC_ADDIi || alu.opcode() == AngelScript::asBC_SUBIi ||
                  alu.opcode() == AngelScript::asBC_MULIi)
                imm_bits = static_cast<std::uint32_t>(alu.integerAfterWords());
              else
                imm_bits = FloatBits32(alu.singleAfterWords());
              if (emitter.EmitGlobalRmw(ins.var0(), static_cast<std::uintptr_t>(ins.pointer()), alu.opcode(),
                                        imm_bits)) {
                block.emitted = true;
                count_translated(ins.opcode());
                count_translated(alu.opcode());
                count_translated(write.opcode());
                pc = static_cast<std::uint32_t>(after_alu + write_size);
                continue;
              }
            }
          }
        }

        if ((ins.opcode() == AngelScript::asBC_LoadThisR || ins.opcode() == AngelScript::asBC_LoadRObjR) &&
            next < length && find_block(next) == nullptr) {
          const Instruction follower(blob + next);
          const auto follower_size = follower.size();
          const bool memory_op = follower.opcode() == AngelScript::asBC_RDR1 ||
                                 follower.opcode() == AngelScript::asBC_RDR2 ||
                                 follower.opcode() == AngelScript::asBC_RDR4 ||
                                 follower.opcode() == AngelScript::asBC_RDR8 ||
                                 follower.opcode() == AngelScript::asBC_WRTV1 ||
                                 follower.opcode() == AngelScript::asBC_WRTV2 ||
                                 follower.opcode() == AngelScript::asBC_WRTV4 ||
                                 follower.opcode() == AngelScript::asBC_WRTV8;
          if (memory_op && follower_size != 0 && next + follower_size <= length) {
            const std::int64_t after_follower = next + follower_size;
            if (!ValueRegisterLiveAt(value_register_liveness, after_follower, length)) {
              asmjit::Label fault;
              const auto outcome =
                  ins.opcode() == AngelScript::asBC_LoadThisR
                      ? emitter.EmitThisMemoryFused(follower.opcode(), follower.var0(), ins.sword0(), &fault)
                      : emitter.EmitRObjMemoryFused(follower.opcode(), follower.var0(), ins.var0(),
                                                    ins.sword1(), &fault);
              if (outcome != Emitter::Outcome::Unsupported) {
                if (outcome == Emitter::Outcome::TranslatedWithFaultRoute)
                  fault_stubs.emplace_back(fault, pc);
                block.emitted = true;
                count_translated(ins.opcode());
                count_translated(follower.opcode());
                pc = static_cast<std::uint32_t>(after_follower);
                continue;
              }
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_LDV && next < length && find_block(next) == nullptr) {
          const Instruction follower(blob + next);
          const auto follower_size = follower.size();
          const auto follower_op = follower.opcode();
          const std::int64_t after_follower = next + follower_size;
          if (follower_size != 0 && after_follower <= length &&
              !branch_target_mark[static_cast<std::size_t>(next)]) {
            const PromotedVar* promoted = nullptr;
            for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
              if (abi.promoted[pi].var == ins.var0()) {
                promoted = &abi.promoted[pi];
                break;
              }
            }
            if (!ValueRegisterLiveAt(value_register_liveness, after_follower, length) &&
                (follower_op == AngelScript::asBC_INCi || follower_op == AngelScript::asBC_DECi ||
                 follower_op == AngelScript::asBC_INCi64 || follower_op == AngelScript::asBC_DECi64)) {
              const bool wide = follower_op == AngelScript::asBC_INCi64 || follower_op == AngelScript::asBC_DECi64;
              const bool inc = follower_op == AngelScript::asBC_INCi || follower_op == AngelScript::asBC_INCi64;
              const asmjit::Operand target =
                  (promoted != nullptr && !promoted->is_xmm)
                      ? (wide ? asmjit::Operand(promoted->reg) : asmjit::Operand(promoted->reg.r32()))
                      : (wide ? asmjit::Operand(asmjit::x86::qword_ptr(
                                    abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize)))
                              : asmjit::Operand(asmjit::x86::dword_ptr(
                                    abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize))));
              a.emit(inc ? asmjit::x86::Inst::kIdAdd : asmjit::x86::Inst::kIdSub, target, asmjit::Imm(1));
              block.emitted = true;
              count_translated(ins.opcode());
              count_translated(follower_op);
              pc = static_cast<std::uint32_t>(after_follower);
              continue;
            }
            if (!ValueRegisterLiveAt(value_register_liveness, after_follower, length) &&
                (follower_op == AngelScript::asBC_INCf || follower_op == AngelScript::asBC_DECf ||
                 follower_op == AngelScript::asBC_INCd || follower_op == AngelScript::asBC_DECd)) {
              const bool wide = follower_op == AngelScript::asBC_INCd || follower_op == AngelScript::asBC_DECd;
              const bool inc = follower_op == AngelScript::asBC_INCf || follower_op == AngelScript::asBC_INCd;
              const unsigned inst = wide ? (inc ? asmjit::x86::Inst::kIdAddsd : asmjit::x86::Inst::kIdSubsd)
                                         : (inc ? asmjit::x86::Inst::kIdAddss : asmjit::x86::Inst::kIdSubss);
              const std::uint64_t bits = wide ? 0x3FF0000000000000ull : 0x3F800000ull;
              const auto constant = abi.constants->Intern(a, bits, wide ? 8 : 4);
              const auto mem = wide ? asmjit::x86::qword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize))
                                    : asmjit::x86::dword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize));
              if (promoted != nullptr && promoted->is_xmm) {
                a.emit(inst, promoted->vec, constant);
              } else if (promoted != nullptr) {
                if (wide)
                  a.movq(asmjit::x86::xmm0, promoted->reg);
                else
                  a.movd(asmjit::x86::xmm0, promoted->reg.r32());
                a.emit(inst, asmjit::x86::xmm0, constant);
                if (wide)
                  a.movq(promoted->reg, asmjit::x86::xmm0);
                else
                  a.movd(promoted->reg.r32(), asmjit::x86::xmm0);
              } else {
                if (wide)
                  a.movsd(asmjit::x86::xmm0, mem);
                else
                  a.movss(asmjit::x86::xmm0, mem);
                a.emit(inst, asmjit::x86::xmm0, constant);
                if (wide)
                  a.movsd(mem, asmjit::x86::xmm0);
                else
                  a.movss(mem, asmjit::x86::xmm0);
              }
              block.emitted = true;
              count_translated(ins.opcode());
              count_translated(follower_op);
              pc = static_cast<std::uint32_t>(after_follower);
              continue;
            }
            if ((follower_op == AngelScript::asBC_RDR4 || follower_op == AngelScript::asBC_INCi ||
                 follower_op == AngelScript::asBC_DECi) &&
                find_block(after_follower) == nullptr && after_follower < length) {
              const Instruction second(blob + after_follower);
              const auto second_size = second.size();
              const std::int64_t after_second = after_follower + second_size;
              if (second_size != 0 && after_second <= length &&
                  find_block(after_follower) == nullptr &&
                  !branch_target_mark[static_cast<std::size_t>(after_follower)] &&
                  !ValueRegisterLiveAt(value_register_liveness, after_second, length)) {
                const bool post = follower_op == AngelScript::asBC_RDR4 &&
                                  (second.opcode() == AngelScript::asBC_INCi || second.opcode() == AngelScript::asBC_DECi);
                const bool pre = (follower_op == AngelScript::asBC_INCi || follower_op == AngelScript::asBC_DECi) &&
                                 second.opcode() == AngelScript::asBC_RDR4;
                if (post || pre) {
                  const std::int32_t temp = post ? follower.var0() : second.var0();
                  const auto inc_op = post ? second.opcode() : follower_op;
                  const bool inc = inc_op == AngelScript::asBC_INCi;
                  if (!post) {
                    emitter.FoldAddSubImmediate32(ins.var0(), ins.var0(), 1, inc);
                    emitter.FoldCopyVar32(temp, ins.var0());
                  } else {
                    emitter.FoldCopyVar32(temp, ins.var0());
                    emitter.FoldAddSubImmediate32(ins.var0(), ins.var0(), 1, inc);
                  }
                  block.emitted = true;
                  count_translated(ins.opcode());
                  count_translated(follower_op);
                  count_translated(second.opcode());
                  pc = static_cast<std::uint32_t>(after_second);
                  continue;
                }
              }
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_PshVPtr && next < length && find_block(next) == nullptr) {
          const Instruction refcpy(blob + next);
          const auto refcpy_size = refcpy.size();
          const std::int64_t after_refcpy = next + refcpy_size;
          if (refcpy.opcode() == AngelScript::asBC_RefCpyV && refcpy_size != 0 &&
              after_refcpy < length && find_block(after_refcpy) == nullptr) {
            const Instruction pop(blob + after_refcpy);
            const auto pop_size = pop.size();
            const auto* type = reinterpret_cast<const AngelScript::asITypeInfo*>(refcpy.pointer());
            if (pop.opcode() == AngelScript::asBC_PopPtr && pop_size != 0 &&
                after_refcpy + pop_size <= length && type != nullptr) {
              const std::int64_t after_all = after_refcpy + pop_size;
              load_var64(ins.var0(), asmjit::x86::r11);
              if ((type->GetFlags() & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) != 0) {
                store_var64(refcpy.var0(), asmjit::x86::r11);
              } else {
                a.lea(asmjit::x86::r10,
                      asmjit::x86::ptr(reg::kFramePointer,
                                       -refcpy.var0() * static_cast<std::int32_t>(kDwordSize)));
                emit_handle_refcopy_update(type, next, after_all);
              }
              block.emitted = true;
              count_translated(ins.opcode());
              count_translated(refcpy.opcode());
              count_translated(pop.opcode());
              pc = static_cast<std::uint32_t>(after_all);
              continue;
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_VAR && next < length && find_block(next) == nullptr) {
          const Instruction pga(blob + next);
          const auto pga_size = pga.size();
          const std::int64_t after_pga = next + pga_size;
          if ((pga.opcode() == AngelScript::asBC_PGA || pga.opcode() == AngelScript::asBC_FuncPtr) &&
              pga_size != 0 && after_pga < length && find_block(after_pga) == nullptr) {
            const Instruction getobjref(blob + after_pga);
            const auto get_size = getobjref.size();
            const std::int64_t after_get = after_pga + get_size;
            if (getobjref.opcode() == AngelScript::asBC_GETOBJREF && get_size != 0 &&
                getobjref.word0() == 2 && after_get < length && find_block(after_get) == nullptr) {
              const Instruction refcpy(blob + after_get);
              const auto refcpy_size = refcpy.size();
              const std::int64_t after_refcpy = after_get + refcpy_size;
              if (refcpy.opcode() == AngelScript::asBC_REFCPY && refcpy_size != 0 &&
                  after_refcpy < length && find_block(after_refcpy) == nullptr) {
                const Instruction pop(blob + after_refcpy);
                const auto pop_size = pop.size();
                const auto* type = reinterpret_cast<const AngelScript::asITypeInfo*>(refcpy.pointer());
                if (pop.opcode() == AngelScript::asBC_PopPtr && pop_size != 0 &&
                    after_refcpy + pop_size <= length && type != nullptr) {
                  const std::int64_t after_all = after_refcpy + pop_size;
                  load_var64(ins.var0(), asmjit::x86::r11);
                  if ((type->GetFlags() & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) != 0) {
                    a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(pga.pointer())));
                    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rax), asmjit::x86::r11);
                  } else {
                    a.mov(asmjit::x86::r10, asmjit::Imm(static_cast<std::uint64_t>(pga.pointer())));
                    emit_handle_refcopy_update(type, after_get, after_all);
                  }
                  block.emitted = true;
                  count_translated(ins.opcode());
                  count_translated(pga.opcode());
                  count_translated(getobjref.opcode());
                  count_translated(refcpy.opcode());
                  count_translated(pop.opcode());
                  pc = static_cast<std::uint32_t>(after_all);
                  continue;
                }
              }
            }
          }
        }

        if (ins.opcode() == AngelScript::asBC_PshVPtr && next < length && find_block(next) == nullptr) {
          const Instruction pop(blob + next);
          const auto pop_size = pop.size();
          const std::int64_t after_pop = next + pop_size;
          if (pop.opcode() == AngelScript::asBC_PopRPtr && pop_size != 0 &&
              after_pop < length && find_block(after_pop) == nullptr) {
            const Instruction mem(blob + after_pop);
            const auto mem_size = mem.size();
            const auto mem_op = mem.opcode();
            const bool mem_read = mem_op == AngelScript::asBC_RDR1 || mem_op == AngelScript::asBC_RDR2 ||
                                  mem_op == AngelScript::asBC_RDR4 || mem_op == AngelScript::asBC_RDR8;
            const bool mem_write = mem_op == AngelScript::asBC_WRTV1 || mem_op == AngelScript::asBC_WRTV2 ||
                                   mem_op == AngelScript::asBC_WRTV4 || mem_op == AngelScript::asBC_WRTV8;
            if ((mem_read || mem_write) && mem_size != 0 && after_pop + mem_size <= length) {
              asmjit::x86::Gp base;
              bool base_ready = false;
              const PromotedVar* ptr_promoted = nullptr;
              for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
                if (abi.promoted[pi].var == ins.var0()) {
                  ptr_promoted = &abi.promoted[pi];
                  break;
                }
              }
              if (ptr_promoted != nullptr && !ptr_promoted->is_xmm) {
                base = ptr_promoted->reg;
                base_ready = true;
              } else if (ptr_promoted == nullptr) {
                base = asmjit::x86::r10;
                a.mov(base, asmjit::x86::qword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize)));
                base_ready = true;
              }
              if (base_ready) {
                emitter.EmitMemoryThroughRegister(mem_op, mem.var0(), base);
                if (ValueRegisterLiveAt(value_register_liveness, after_pop + mem_size, length))
                  a.mov(reg::kValueRegister, base);
                block.emitted = true;
                count_translated(ins.opcode());
                count_translated(pop.opcode());
                count_translated(mem_op);
                pc = static_cast<std::uint32_t>(after_pop + mem_size);
                continue;
              }
            }
          }
        }

        if ((ins.opcode() == AngelScript::asBC_PshVPtr || ins.opcode() == AngelScript::asBC_PSF ||
             ins.opcode() == AngelScript::asBC_PshRPtr) &&
            next < length && find_block(next) == nullptr) {
          const Instruction pop(blob + next);
          if (pop.opcode() == AngelScript::asBC_PopRPtr && pop.size() != 0) {
            if (ins.opcode() == AngelScript::asBC_PshVPtr) {
              const PromotedVar* promoted = nullptr;
              for (std::size_t pi = 0; pi < abi.promoted_count; ++pi) {
                if (abi.promoted[pi].var == ins.var0()) {
                  promoted = &abi.promoted[pi];
                  break;
                }
              }
              if (promoted != nullptr && !promoted->is_xmm)
                a.mov(reg::kValueRegister, promoted->reg);
              else if (promoted != nullptr)
                a.movq(reg::kValueRegister, promoted->vec);
              else
                a.mov(reg::kValueRegister,
                      asmjit::x86::qword_ptr(abi.fp, -ins.var0() * static_cast<std::int32_t>(kDwordSize)));
            } else if (ins.opcode() == AngelScript::asBC_PSF) {
              a.lea(reg::kValueRegister,
                    asmjit::x86::ptr(reg::kFramePointer, -ins.var0() * static_cast<std::int32_t>(kDwordSize)));
            }
            block.emitted = true;
            count_translated(ins.opcode());
            count_translated(pop.opcode());
            pc = static_cast<std::uint32_t>(next + pop.size());
            continue;
          }
        }

        asmjit::Label fault;
        const auto outcome = emitter.Emit(ins, &fault);

        // Read off the outcome rather than assumed, and read here rather than at the branch: the only
        // thing that can make the flags live is the instruction emitted last, and this is the emission
        // that just happened.
        value_flags_live = outcome == Emitter::Outcome::TranslatedWithValueFlags;

        if (outcome == Emitter::Outcome::Unsupported) {
          // The instruction is outside the translated set - a call, an object lifetime operation, a
          // string operation. Everything from here on runs interpreted, and the interpreter will hand
          // control back at the next JitEntry it reaches.
          //
          // This is the only site that records a translation gap, and it is the right one to be the
          // only one: an instruction the emitter has no case for reaches here and is counted, while an
          // instruction after it that the emitter *does* have a case for is never handed to the
          // emitter at all - translation of this block has already stopped. The two are both missing
          // from the translated count and mean different things, and this is what tells them apart.
          if (current_variant == 0)
            ++result.opcodes_unimplemented[static_cast<std::uint8_t>(ins.opcode())];
          emit_exit(pc);
          terminated = true;
          break;
        }

        if (outcome == Emitter::Outcome::TranslatedWithFaultRoute) {
          // The guard already branches here out of line, so the fall-through path - the one a working
          // division takes - has not been charged for it. The exit is deferred to the end of the
          // function rather than emitted here: putting it inline would mean jumping over it on the
          // fast path, which is the second branch the out-of-line guard exists to avoid.
          //
          // What the exit publishes is this instruction's own address, which is what the interpreter's
          // own fault paths publish too. That is what makes handing back correct rather than merely
          // safe: the interpreter resumes *at the instruction*, re-runs it, and raises from the one
          // place that knows how. It also means a fault site must not leave any partial effect behind
          // - the instruction is about to run a second time - which is why every guard below tests its
          // condition before storing anything.
          fault_stubs.emplace_back(fault, pc);
        }

        block.emitted = true;
        count_translated(ins.opcode());
        pc = static_cast<std::uint32_t>(next);
      }

      if (!terminated) {
        // Only reachable if the function's bytecode ends without a terminator, which the compiler
        // does not produce - every path ends in a RET. Treated as a block that does not translate so
        // that nothing is published for it: a branch into the label below hands the instruction back
        // to the interpreter and the VM continues from there, rather than re-entering the block it
        // just left.
        block.emitted = false;
        emit_exit(offset);
      } else if (!block.emitted) {
        // Declared as a branch target but never reached by anything translatable. It still needs a
        // body, because a native jump into it must land on something that returns to the VM.
        emit_exit(offset);
      }
    }

    // The exits the guards and the suspend checks branch to, past everything that can fall into them.
    // Nothing reaches this point by falling: a block ends by transferring, and a transfer is a jump or
    // a return - the one exception being a fall-through into the block emitted next, and the last block
    // has no next block to fall into. So an exit here is only ever entered through the branch that
    // names it, and a branch to a label bound after every block is a branch over all of them.
    //
    // Emitted in the order they were collected, which is the order their instructions appear in. The
    // only thing that depends on the order is the size of the branches that reach each one.
    for (const auto& [label, stub_pc] : fault_stubs) {
      a.bind(label);
      emit_exit(stub_pc);
    }

    for (const auto& stub : suspend_check_stubs) {
      // A leaf function can have promoted variables in volatile registers. The slow path calls out
      // to the line callback and uses r10 as scratch, so any such registers are saved across it.
      std::array<const PromotedVar*, 16> volatile_gp{};
      std::array<const PromotedVar*, 16> volatile_xmm{};
      std::size_t volatile_gp_count = 0;
      std::size_t volatile_xmm_count = 0;
      for (std::size_t i = 0; i < promotion.count; ++i) {
        const auto& promoted = promotion.vars[i];
        if (!promoted.is_volatile)
          continue;
        if (promoted.is_xmm)
          volatile_xmm[volatile_xmm_count++] = &promoted;
        else
          volatile_gp[volatile_gp_count++] = &promoted;
      }
      const std::int32_t save_bytes = static_cast<std::int32_t>(volatile_gp_count * 8 + volatile_xmm_count * 16);
      const std::int32_t save_stack = save_bytes > 0 ? 32 + ((save_bytes + 15) & ~15) : 0;
      const auto save_volatiles = [&]() {
        std::int32_t offset = 32;
        for (std::size_t i = 0; i < volatile_xmm_count; ++i, offset += 16)
          a.movdqu(asmjit::x86::xmmword_ptr(asmjit::x86::rsp, offset), volatile_xmm[i]->vec);
        for (std::size_t i = 0; i < volatile_gp_count; ++i, offset += 8)
          a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp, offset), volatile_gp[i]->reg);
      };
      const auto restore_volatiles = [&]() {
        std::int32_t offset = 32;
        for (std::size_t i = 0; i < volatile_xmm_count; ++i, offset += 16)
          a.movdqu(volatile_xmm[i]->vec, asmjit::x86::xmmword_ptr(asmjit::x86::rsp, offset));
        for (std::size_t i = 0; i < volatile_gp_count; ++i, offset += 8)
          a.mov(volatile_gp[i]->reg, asmjit::x86::qword_ptr(asmjit::x86::rsp, offset));
      };

      a.bind(stub.slow);
      if (save_stack > 0) {
        a.sub(asmjit::x86::rsp, save_stack);
        save_volatiles();
      }

      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(
                                   blob_address + static_cast<std::uintptr_t>(stub.pc) * sizeof(ByteCode))));
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)),
            asmjit::x86::rax);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)),
            reg::kStackPointer);
      a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)),
            reg::kValueRegister);

      const asmjit::Label after_callback = a.new_label();
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextLineCallback), 0);
      a.je(after_callback);
      a.mov(asmjit::x86::rcx, asmjit::x86::r10);
      call_native(reinterpret_cast<std::uintptr_t>(&InvokeLineCallback));
      a.bind(after_callback);

      const asmjit::Label suspended = a.new_label();
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextDoSuspend), 0);
      a.jne(suspended);
      if (save_stack > 0) {
        restore_volatiles();
        a.add(asmjit::x86::rsp, save_stack);
      }
      a.jmp(stub.resume);

      a.bind(suspended);
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_SUSPENDED));
      if (save_stack > 0) {
        restore_volatiles();
        a.add(asmjit::x86::rsp, save_stack);
      }
      a.mov(asmjit::x86::rax, asmjit::Imm(static_cast<std::uint64_t>(
                                   blob_address + static_cast<std::uintptr_t>(stub.next) * sizeof(ByteCode))));
      a.jmp(shared_exit);
    }

    for (const auto& [label, stub_pc] : call_interpreter_stubs) {
      a.bind(label);
      emit_exit(stub_pc);
    }

    for (const auto& stub : call_fast_stubs) {
      a.bind(stub.fast_handback);
      a.add(asmjit::x86::rsp, 96);
      a.jmp(stub.handback);

      a.bind(stub.slow);
      a.mov(asmjit::x86::rcx, reg::kRegs);
      a.mov(asmjit::x86::rdx, asmjit::Imm(static_cast<std::uint64_t>(engine_address)));
      a.mov(asmjit::x86::r8d, asmjit::Imm(stub.function_id));
      call_native(reinterpret_cast<std::uintptr_t>(stub.interface_call ? &runtime::EnterInterfaceMethod
                                                                       : &runtime::EnterScriptFunction));
      a.test(asmjit::x86::al, asmjit::x86::al);
      a.je(stub.handback);
      a.mov(reg::kStackPointer,
            asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)));
      a.mov(reg::kValueRegister,
            asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)));
      a.jmp(stub.resume);
    }

    for (const auto& stub : call_ptr_fast_stubs) {
      a.bind(stub.fast_handback);
      a.add(asmjit::x86::rsp, 96);
      a.jmp(stub.handback);

      const asmjit::Label handback_interpreter = a.new_label();
      const asmjit::Label callee_current = a.new_label();
      a.bind(stub.slow);
      publish_registers(stub.pc);
      a.mov(asmjit::x86::rcx, reg::kRegs);
      a.mov(asmjit::x86::edx, asmjit::Imm(stub.frame_offset));
      call_native(reinterpret_cast<std::uintptr_t>(&runtime::EnterFunctionPointer));
      a.cmp(asmjit::x86::al, static_cast<std::int32_t>(2));
      a.je(stub.resume);
      a.test(asmjit::x86::al, asmjit::x86::al);
      a.je(handback_interpreter);
      a.jmp(callee_current);
      a.bind(handback_interpreter);
      emit_exit(stub.pc);
      a.bind(callee_current);
      flush_promoted();
      emit_epilogue();
    }

    for (const auto& stub : engine_check_stubs) {
      const asmjit::Label check_status = a.new_label();
      a.bind(stub.slow);
      a.mov(asmjit::x86::r10, asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffContext)));
      a.cmp(asmjit::x86::byte_ptr(asmjit::x86::r10, kOffContextDoSuspend), 0);
      a.je(check_status);
      a.mov(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_SUSPENDED));
      a.jmp(stub.bail);
      a.bind(check_status);
      a.cmp(asmjit::x86::dword_ptr(asmjit::x86::r10, kOffContextStatus),
            static_cast<std::int32_t>(AngelScript::asEXECUTION_ACTIVE));
      a.jne(stub.bail);
      a.jmp(stub.resume);
      a.bind(stub.bail);
      emit_exit(stub.resume_dwords);
    }

    for (const auto& label : call_handback_stubs) {
      a.bind(label);
      flush_promoted();
      emit_epilogue();
    }

    for (const auto& [label, stub_pc] : fast_bail_stubs) {
      a.bind(label);
      emit_exit(stub_pc);
    }

    } // end variant loop

    for (auto& block : blocks) {
      if (!block.emitted)
        continue;
      if (block.first_jit_entry == kNoJitEntry && block.extra_jit_entries.empty())
        continue;
      a.bind(block.dispatch);
      a.cmp(asmjit::x86::byte_ptr(reg::kRegs, static_cast<std::int32_t>(kOffDoProcessSuspend)), 0);
      a.jne(block.label);
      a.jmp(block.label_fast);
    }

    // Exits that hand back mid-function publish promoted locals first. A return jumps straight to
    // the publication block: its frame is being discarded, so flushing locals would be dead stores.
    a.bind(shared_exit);
    flush_promoted();
    a.bind(publish_exit);
    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffProgramPointer)), asmjit::x86::rax);
    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffStackPointer)), reg::kStackPointer);
    a.mov(asmjit::x86::qword_ptr(reg::kRegs, static_cast<std::int32_t>(kOffValueRegister)), reg::kValueRegister);
    emit_epilogue();

    for (const auto& constant : constant_pool.entries) {
      a.bind(constant.label);
      if (constant.width == 4)
        a.embed_uint32(static_cast<std::uint32_t>(constant.bits));
      else
        a.embed_uint64(constant.bits);
    }

    // Every label has been bound by this point - the exits by the loops above, every other label by
    // the instruction that made it - so nothing a branch was waiting on is still waiting. A fixup
    // still outstanding is a branch to a label nothing binds, and asmjit encodes an unbound label as
    // a displacement of zero, which for a branch is the instruction *after* it: the check the branch
    // was emitted for silently does nothing, the code assembles, and no error is reported anywhere.
    // That is not hypothetical - it is what `asBC_COPY`'s destination-pointer guard did until the
    // emitter stopped letting its second guard overwrite the first guard's label.
    //
    // The function is declined rather than published in that state. A guard that does not guard is a
    // wrong answer, and a function that runs interpreted is only a slow one.
    if (!errors.ok() || code.has_unresolved_fixups())
      return result;

    // Read before the code is relocated: `add` flattens and moves the sections, and while the final
    // size is the same, asking before the move keeps this a statement about what was emitted rather
    // than about what the allocator did with it.
    result.code_size = code.code_size();

    // ------------------------------------------------------------------------
    // Publish
    // ------------------------------------------------------------------------
    AngelScript::asJITFunction entry = nullptr;
    if (runtime.add(&entry, &code) != asmjit::kErrorOk || entry == nullptr)
      return result;

    // Nothing above this line has touched the function, so a failure anywhere leaves it exactly as it
    // was and running correctly interpreted. Everything below is the point of no return: the entry
    // points have to be written, and a failure to write them would leave compiled code unreachable
    // rather than leave the function broken.
    result.entry = entry;

    for (const auto& block : blocks) {
      if (!block.emitted)
        continue;

      const auto publish_entry = [&](std::uint32_t jit_entry) {
        // The VM re-reads the pointer argument every time it reaches this instruction, so the address
        // has to be the relocated one, not the pre-relocation offset. `add` has already moved the
        // code to its final address by this point, which is why this runs after it and not before.
        const auto target = reinterpret_cast<std::uintptr_t>(entry) + code.label_offset_from_base(block.dispatch);
        PointerArgument(const_cast<ByteCode*>(blob) + jit_entry) = static_cast<AngelScript::asPWORD>(target);
        ++result.entries_published;
      };
      if (block.first_jit_entry != kNoJitEntry)
        publish_entry(block.first_jit_entry);
      for (const std::uint32_t jit_entry : block.extra_jit_entries)
        publish_entry(jit_entry);

      ++result.blocks_emitted;
    }

    if (result.entries_published == 0) {
      // Every block was reached by a branch and none by a JitEntry, so the VM has no way in. The code
      // is correct but unreachable; handing it to the engine would mean the function is reported as
      // compiled while continuing to be interpreted.
      //
      // The walked counts are deliberately kept rather than cleared with the rest. A function the JIT
      // declined still has instructions, and a coverage figure that left them out would report the
      // translated fraction of the functions that were easy to translate rather than of the program -
      // which is the number that would flatter the result.
      //
      // The other two go to zero, and they have to go together. Nothing in this function was
      // translated - the code is being thrown away - so every instruction in it is untranslated for
      // one reason: it is code the emitter never delivered. Leaving the gaps counted would report a
      // function with no entry points as though the emitter had choked on it, which is the opposite
      // of what happened and would point the next piece of work at the wrong opcode.
      runtime.release(entry);
      result.entry = nullptr;
      result.code_size = 0;
      result.blocks_emitted = 0;
      result.entries_published = 0;
      result.instructions_translated = 0;
      result.opcodes_translated = {};
      result.opcodes_unimplemented = {};
      return result;
    }

    return result;
  }

} // namespace base::asjit
