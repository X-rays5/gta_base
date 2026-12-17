//
// Created by X-ray on 13/09/2026.
//

#include "bytecode_optimizer.hpp"

#include "bytecode.hpp"

#include <as_config.h>
#include <as_scriptfunction.h>

#include <cstdint>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace base::asjit {
  namespace {
    struct Decoded {
      std::uint32_t offset = 0;
      std::uint32_t size = 0;
      AngelScript::asEBCInstr opcode = AngelScript::asBC_PopPtr;
    };

    void WriteSelfCopy(ByteCode* at, std::int32_t var, bool wide);

    struct VarAccess {
      bool reads = false;
      bool writes = false;
    };

    [[nodiscard]] bool IsBinary3_32(AngelScript::asEBCInstr op) noexcept {
      switch (op) {
      case AngelScript::asBC_ADDi:
      case AngelScript::asBC_SUBi:
      case AngelScript::asBC_MULi:
      case AngelScript::asBC_DIVi:
      case AngelScript::asBC_MODi:
      case AngelScript::asBC_BAND:
      case AngelScript::asBC_BOR:
      case AngelScript::asBC_BXOR:
      case AngelScript::asBC_BSLL:
      case AngelScript::asBC_BSRL:
      case AngelScript::asBC_BSRA:
      case AngelScript::asBC_DIVu:
      case AngelScript::asBC_MODu:
      case AngelScript::asBC_ADDf:
      case AngelScript::asBC_SUBf:
      case AngelScript::asBC_MULf:
      case AngelScript::asBC_DIVf:
      case AngelScript::asBC_MODf:
      case AngelScript::asBC_ADDd:
      case AngelScript::asBC_SUBd:
      case AngelScript::asBC_MULd:
      case AngelScript::asBC_DIVd:
      case AngelScript::asBC_MODd:
      case AngelScript::asBC_POWf:
      case AngelScript::asBC_POWd:
      case AngelScript::asBC_POWdi:
      case AngelScript::asBC_POWi:
      case AngelScript::asBC_POWu:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsBinary3_64(AngelScript::asEBCInstr op) noexcept {
      switch (op) {
      case AngelScript::asBC_ADDi64:
      case AngelScript::asBC_SUBi64:
      case AngelScript::asBC_MULi64:
      case AngelScript::asBC_DIVi64:
      case AngelScript::asBC_MODi64:
      case AngelScript::asBC_BAND64:
      case AngelScript::asBC_BOR64:
      case AngelScript::asBC_BXOR64:
      case AngelScript::asBC_BSLL64:
      case AngelScript::asBC_BSRL64:
      case AngelScript::asBC_BSRA64:
      case AngelScript::asBC_DIVu64:
      case AngelScript::asBC_MODu64:
      case AngelScript::asBC_POWi64:
      case AngelScript::asBC_POWu64:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsImmediate2_32(AngelScript::asEBCInstr op) noexcept {
      return op == AngelScript::asBC_ADDIi || op == AngelScript::asBC_SUBIi ||
             op == AngelScript::asBC_MULIi;
    }

    [[nodiscard]] bool IsBinaryConversion(AngelScript::asEBCInstr op) noexcept {
      switch (op) {
      case AngelScript::asBC_iTOd:
      case AngelScript::asBC_uTOd:
      case AngelScript::asBC_fTOd:
      case AngelScript::asBC_dTOi:
      case AngelScript::asBC_dTOu:
      case AngelScript::asBC_dTOf:
      case AngelScript::asBC_iTOi64:
      case AngelScript::asBC_uTOi64:
      case AngelScript::asBC_i64TOi:
      case AngelScript::asBC_i64TOf:
      case AngelScript::asBC_u64TOf:
      case AngelScript::asBC_fTOi64:
      case AngelScript::asBC_fTOu64:
        return true;
      default:
        return false;
      }
    }

    // Variable reads/writes for the instructions the copy-coalescing pass understands. Any unknown
    // instruction or side-effecting call conservatively reads the queried variable.
    [[nodiscard]] VarAccess VariableAccess(const Instruction& ins, std::int32_t var) noexcept {
      const auto op = ins.opcode();
      if (IsBranch(op) || op == AngelScript::asBC_RET || op == AngelScript::asBC_JitEntry ||
          op == AngelScript::asBC_SUSPEND)
        return {};
      const auto v0 = ins.var0();
      const auto v1 = ins.var1();
      const auto v2 = ins.var2();
      const auto is = [var](std::int32_t v) { return v == var; };
      switch (op) {
      case AngelScript::asBC_PopPtr:
      case AngelScript::asBC_PshC4:
      case AngelScript::asBC_PshC8:
      case AngelScript::asBC_PshNull:
      case AngelScript::asBC_SwapPtr:
      case AngelScript::asBC_PshRPtr:
      case AngelScript::asBC_PopRPtr:
      case AngelScript::asBC_RDSPtr:
      case AngelScript::asBC_PshGPtr:
      case AngelScript::asBC_PshG4:
      case AngelScript::asBC_SetG4:
      case AngelScript::asBC_PGA:
      case AngelScript::asBC_FuncPtr:
      case AngelScript::asBC_OBJTYPE:
      case AngelScript::asBC_TYPEID:
      case AngelScript::asBC_LDG:
      case AngelScript::asBC_ADDSi:
      case AngelScript::asBC_CHKREF:
      case AngelScript::asBC_ChkRefS:
      case AngelScript::asBC_ChkNullS:
      case AngelScript::asBC_ClrHi:
      case AngelScript::asBC_TZ:
      case AngelScript::asBC_TNZ:
      case AngelScript::asBC_TS:
      case AngelScript::asBC_TNS:
      case AngelScript::asBC_TP:
      case AngelScript::asBC_TNP:
      case AngelScript::asBC_COPY:
      case AngelScript::asBC_REFCPY:
      case AngelScript::asBC_Cast:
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
      case AngelScript::asBC_LoadThisR:
        return {};
      case AngelScript::asBC_CpyVtoV4:
      case AngelScript::asBC_CpyVtoV8:
        return {is(v1), is(v0)};
      case AngelScript::asBC_SetV4:
      case AngelScript::asBC_SetV1:
      case AngelScript::asBC_SetV2:
      case AngelScript::asBC_SetV8:
      case AngelScript::asBC_CpyRtoV4:
      case AngelScript::asBC_CpyRtoV8:
      case AngelScript::asBC_CpyGtoV4:
      case AngelScript::asBC_LdGRdR4:
      case AngelScript::asBC_RDR1:
      case AngelScript::asBC_RDR2:
      case AngelScript::asBC_RDR4:
      case AngelScript::asBC_RDR8:
      case AngelScript::asBC_STOREOBJ:
      case AngelScript::asBC_RefCpyV:
        return {false, is(v0)};
      case AngelScript::asBC_CpyVtoR4:
      case AngelScript::asBC_CpyVtoR8:
      case AngelScript::asBC_CpyVtoG4:
      case AngelScript::asBC_PshV4:
      case AngelScript::asBC_PshV8:
      case AngelScript::asBC_PshVPtr:
      case AngelScript::asBC_WRTV1:
      case AngelScript::asBC_WRTV2:
      case AngelScript::asBC_WRTV4:
      case AngelScript::asBC_WRTV8:
      case AngelScript::asBC_PSF:
      case AngelScript::asBC_LDV:
      case AngelScript::asBC_LOADOBJ:
      case AngelScript::asBC_FREE:
      case AngelScript::asBC_ChkNullV:
      case AngelScript::asBC_LoadRObjR:
      case AngelScript::asBC_LoadVObjR:
      case AngelScript::asBC_VAR:
        return {is(v0), false};
      case AngelScript::asBC_ALLOC:
        return {is(v0), is(v0)};
      case AngelScript::asBC_ADDIf:
      case AngelScript::asBC_SUBIf:
      case AngelScript::asBC_MULIf:
        return {is(v1), is(v0)};
      case AngelScript::asBC_NOT:
      case AngelScript::asBC_NEGi:
      case AngelScript::asBC_NEGf:
      case AngelScript::asBC_NEGd:
      case AngelScript::asBC_BNOT:
      case AngelScript::asBC_IncVi:
      case AngelScript::asBC_DecVi:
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
      case AngelScript::asBC_NEGi64:
      case AngelScript::asBC_BNOT64:
      case AngelScript::asBC_i64TOd:
      case AngelScript::asBC_u64TOd:
      case AngelScript::asBC_dTOi64:
      case AngelScript::asBC_dTOu64:
        return {is(v0), is(v0)};
      case AngelScript::asBC_ADDIi:
      case AngelScript::asBC_SUBIi:
      case AngelScript::asBC_MULIi:
        return {is(v1), is(v0)};
      default:
        break;
      }
      if (IsBinary3_32(op) || IsBinary3_64(op))
        return {is(v1) || is(v2), is(v0)};
      if (IsBinaryConversion(op))
        return {is(v1), is(v0)};
      switch (op) {
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu:
      case AngelScript::asBC_CMPf:
      case AngelScript::asBC_CMPd:
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr:
        return {is(v0) || is(v1), false};
      case AngelScript::asBC_CMPIi:
      case AngelScript::asBC_CMPIu:
      case AngelScript::asBC_CMPIf:
      case AngelScript::asBC_JMPP:
        return {is(v0), false};
      default:
        return {true, false};
      }
    }

    [[nodiscard]] bool IsRetargetableProducer(AngelScript::asEBCInstr op, bool wide_copy) noexcept {
      const auto is_faulting_math = [](AngelScript::asEBCInstr candidate) {
        switch (candidate) {
        case AngelScript::asBC_DIVi:
        case AngelScript::asBC_MODi:
        case AngelScript::asBC_DIVu:
        case AngelScript::asBC_MODu:
        case AngelScript::asBC_DIVi64:
        case AngelScript::asBC_MODi64:
        case AngelScript::asBC_DIVu64:
        case AngelScript::asBC_MODu64:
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
          return true;
        default:
          return false;
        }
      };
      if (wide_copy) {
        if (IsBinary3_64(op))
          return !is_faulting_math(op);
        switch (op) {
        case AngelScript::asBC_SetV8:
        case AngelScript::asBC_iTOd:
        case AngelScript::asBC_uTOd:
        case AngelScript::asBC_fTOd:
        case AngelScript::asBC_iTOi64:
        case AngelScript::asBC_uTOi64:
        case AngelScript::asBC_fTOi64:
        case AngelScript::asBC_fTOu64:
          return true;
        default:
          return false;
        }
      }
      if (IsBinary3_32(op))
        return !is_faulting_math(op);
      if (IsImmediate2_32(op))
        return true;
      switch (op) {
      case AngelScript::asBC_SetV4:
      case AngelScript::asBC_SetV1:
      case AngelScript::asBC_SetV2:
      case AngelScript::asBC_dTOi:
      case AngelScript::asBC_dTOu:
      case AngelScript::asBC_dTOf:
      case AngelScript::asBC_i64TOi:
      case AngelScript::asBC_i64TOf:
      case AngelScript::asBC_u64TOf:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsSourceRewritable(AngelScript::asEBCInstr op) noexcept {
      if (IsBinary3_32(op) || IsBinary3_64(op) || IsImmediate2_32(op) || IsBinaryConversion(op))
        return true;
      switch (op) {
      case AngelScript::asBC_CpyVtoV4:
      case AngelScript::asBC_CpyVtoV8:
      case AngelScript::asBC_CpyVtoR4:
      case AngelScript::asBC_CpyVtoR8:
      case AngelScript::asBC_PshV4:
      case AngelScript::asBC_PshV8:
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu:
      case AngelScript::asBC_CMPf:
      case AngelScript::asBC_CMPd:
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr:
      case AngelScript::asBC_CMPIi:
      case AngelScript::asBC_CMPIu:
      case AngelScript::asBC_CMPIf:
        return true;
      default:
        return false;
      }
    }

    // Rewrites reads of `from` to `to` in the instruction's source operands.
    bool RewriteSources(ByteCode* at, std::int32_t from, std::int32_t to) {
      const Instruction ins(at);
      const auto op = ins.opcode();
      bool changed = false;
      const auto replace1 = [&](auto& dst) {
        if (dst == from) {
          dst = static_cast<std::remove_reference_t<decltype(dst)>>(to);
          changed = true;
        }
      };
      if (IsBinary3_32(op) || IsBinary3_64(op)) {
        short v1 = asBC_SWORDARG1(at);
        short v2 = asBC_SWORDARG2(at);
        replace1(v1);
        replace1(v2);
        asBC_SWORDARG1(at) = v1;
        asBC_SWORDARG2(at) = v2;
        return changed;
      }
      if (IsImmediate2_32(op) || IsBinaryConversion(op)) {
        short v1 = asBC_SWORDARG1(at);
        replace1(v1);
        asBC_SWORDARG1(at) = v1;
        return changed;
      }
      switch (op) {
      case AngelScript::asBC_CpyVtoV4:
      case AngelScript::asBC_CpyVtoV8: {
        short v1 = asBC_SWORDARG1(at);
        replace1(v1);
        asBC_SWORDARG1(at) = v1;
        return changed;
      }
      case AngelScript::asBC_CMPi:
      case AngelScript::asBC_CMPu:
      case AngelScript::asBC_CMPf:
      case AngelScript::asBC_CMPd:
      case AngelScript::asBC_CMPi64:
      case AngelScript::asBC_CMPu64:
      case AngelScript::asBC_CmpPtr: {
        short v0 = asBC_SWORDARG0(at);
        short v1 = asBC_SWORDARG1(at);
        replace1(v0);
        replace1(v1);
        asBC_SWORDARG0(at) = v0;
        asBC_SWORDARG1(at) = v1;
        return changed;
      }
      case AngelScript::asBC_CpyVtoR4:
      case AngelScript::asBC_CpyVtoR8:
      case AngelScript::asBC_PshV4:
      case AngelScript::asBC_PshV8:
      case AngelScript::asBC_CMPIi:
      case AngelScript::asBC_CMPIu:
      case AngelScript::asBC_CMPIf: {
        short v0 = asBC_SWORDARG0(at);
        replace1(v0);
        asBC_SWORDARG0(at) = v0;
        return changed;
      }
      default:
        return false;
      }
    }

    struct Liveness {
      const ByteCode* code = nullptr;
      const std::vector<Decoded>* instructions = nullptr;
      const std::vector<std::int32_t>* index_by_offset = nullptr;
      const std::unordered_set<std::int32_t>* named_vars = nullptr;
      std::vector<std::int32_t> succ0;
      std::vector<std::int32_t> succ1;
      std::vector<std::uint32_t> visited;
      std::uint32_t stamp = 0;

      [[nodiscard]] bool IsDeadAfter(std::int32_t index, std::int32_t var) {
        if (index < 0 || static_cast<std::size_t>(index) >= instructions->size())
          return true;
        const auto& list = *instructions;
        const auto named = named_vars != nullptr && named_vars->contains(var);
        std::vector<std::int32_t> work;
        work.reserve(16);
        const auto push_succ = [&](std::int32_t i) {
          if (i < 0 || static_cast<std::size_t>(i) >= list.size())
            return;
          if (visited[static_cast<std::size_t>(i)] == stamp)
            return;
          visited[static_cast<std::size_t>(i)] = stamp;
          work.push_back(i);
        };
        push_succ(succ0[static_cast<std::size_t>(index)]);
        push_succ(succ1[static_cast<std::size_t>(index)]);
        while (!work.empty()) {
          const auto n = work.back();
          work.pop_back();
          const auto& d = list[static_cast<std::size_t>(n)];
          const Instruction ins(code + d.offset);
          if (named && ins.opcode() == AngelScript::asBC_SUSPEND)
            return false;
          const auto access = VariableAccess(ins, var);
          if (access.reads)
            return false;
          if (access.writes)
            continue;
          push_succ(succ0[static_cast<std::size_t>(n)]);
          push_succ(succ1[static_cast<std::size_t>(n)]);
        }
        return true;
      }

      void Build() {
        const auto n = instructions->size();
        succ0.assign(n, -1);
        succ1.assign(n, -1);
        visited.assign(n, 0);
        stamp = 0;
        for (std::size_t i = 0; i < n; ++i) {
          const auto& d = (*instructions)[i];
          const Instruction ins(code + d.offset);
          const auto next = static_cast<std::int32_t>(d.offset) + static_cast<std::int32_t>(d.size);
          const auto target_index = [&](std::int64_t target) -> std::int32_t {
            if (target < 0 || target >= static_cast<std::int64_t>(index_by_offset->size()))
              return -1;
            return (*index_by_offset)[static_cast<std::size_t>(target)];
          };
          if (ins.opcode() == AngelScript::asBC_RET)
            continue;
          if (ins.opcode() == AngelScript::asBC_JMP) {
            succ0[i] = target_index(static_cast<std::int64_t>(next) + ins.displacement());
          } else if (IsConditionalBranch(ins.opcode())) {
            succ0[i] = target_index(static_cast<std::int64_t>(next) + ins.displacement());
            succ1[i] = target_index(next);
          } else if (i + 1 < n) {
            succ0[i] = static_cast<std::int32_t>(i + 1);
          }
        }
      }

      void NextStamp() { ++stamp; }
    };

    void CoalesceCopies(ByteCode* code, const std::vector<Decoded>& instructions,
                                      const std::vector<std::int32_t>& index_by_offset,
                                      const std::unordered_set<std::int32_t>& named_vars) {
      Liveness live;
      live.code = code;
      live.instructions = &instructions;
      live.index_by_offset = &index_by_offset;
      live.named_vars = &named_vars;
      live.Build();

      std::unordered_set<std::uint32_t> branch_targets;
      for (const auto& d : instructions) {
        if (!IsBranch(d.opcode))
          continue;
        const Instruction ins(code + d.offset);
        const auto target = static_cast<std::int64_t>(d.offset) + static_cast<std::int64_t>(d.size) +
                            ins.displacement();
        if (target >= 0)
          branch_targets.insert(static_cast<std::uint32_t>(target));
      }

      for (int round = 0; round < 4; ++round) {
        bool changed = false;
        const auto n = static_cast<std::int32_t>(instructions.size());

        // Forward: copy into a temporary, immediately consumed by a supported instruction.
        for (std::int32_t i = 0; i + 1 < n; ++i) {
          const auto& first = instructions[static_cast<std::size_t>(i)];
          const auto& second = instructions[static_cast<std::size_t>(i + 1)];
          if (first.offset + first.size != second.offset)
            continue;
          if (branch_targets.contains(second.offset))
            continue;
          if (first.opcode != AngelScript::asBC_CpyVtoV4 && first.opcode != AngelScript::asBC_CpyVtoV8)
            continue;
          const Instruction copy(code + first.offset);
          const auto t = copy.var0();
          const auto s = copy.var1();
          if (t == s)
            continue;
          const Instruction consumer(code + second.offset);
          if (!IsSourceRewritable(consumer.opcode()))
            continue;
          const bool consumer_writes_t = VariableAccess(consumer, t).writes;
          if (!consumer_writes_t) {
            live.NextStamp();
            if (!live.IsDeadAfter(i + 1, t))
              continue;
          }
          if (!RewriteSources(code + second.offset, t, s))
            continue;
          WriteSelfCopy(code + first.offset, t, first.opcode == AngelScript::asBC_CpyVtoV8);
          changed = true;
        }

        // Backward: producer into temporary, immediately copied into the real destination.
        for (std::int32_t i = 1; i < n; ++i) {
          const auto& prev = instructions[static_cast<std::size_t>(i - 1)];
          const auto& copy_d = instructions[static_cast<std::size_t>(i)];
          if (prev.offset + prev.size != copy_d.offset)
            continue;
          if (branch_targets.contains(copy_d.offset))
            continue;
          if (copy_d.opcode != AngelScript::asBC_CpyVtoV4 && copy_d.opcode != AngelScript::asBC_CpyVtoV8)
            continue;
          const bool wide = copy_d.opcode == AngelScript::asBC_CpyVtoV8;
          const Instruction copy(code + copy_d.offset);
          const auto d = copy.var0();
          const auto t = copy.var1();
          if (d == t)
            continue;
          const Instruction prod(code + prev.offset);
          if (prod.var0() != t || !IsRetargetableProducer(prod.opcode(), wide))
            continue;
          live.NextStamp();
          if (!live.IsDeadAfter(i, t))
            continue;
          ByteCode* const producer_at = code + prev.offset;
          asBC_SWORDARG0(producer_at) = static_cast<short>(d);
          WriteSelfCopy(code + copy_d.offset, d, wide);
          changed = true;
        }

        if (!changed)
          break;
      }
    }


    // Writes a 2-dword self-copy over a dead instruction slot. CpyVtoV4/V8 are both two dwords, so
    // the bytecode layout does not move; the interpreter reads and writes the same slot, and the JIT
    // already emits nothing for it.
    void WriteSelfCopy(ByteCode* at, std::int32_t var, bool wide) {
      at[0] = 0;
      *reinterpret_cast<AngelScript::asBYTE*>(at) = static_cast<AngelScript::asBYTE>(
          wide ? AngelScript::asBC_CpyVtoV8 : AngelScript::asBC_CpyVtoV4);
      asBC_SWORDARG0(at) = static_cast<short>(var);
      asBC_SWORDARG1(at) = static_cast<short>(var);
    }

    struct VarWrite {
      bool pure = false;       // no side effect beyond writing var0
      bool writes = false;
      bool reads_operand = true;
      std::int32_t var = 0;
      std::int32_t other_operand = 0; // for single extra operand reads
      std::uint8_t width = 0; // 4 or 8 for the write
      std::int32_t var1 = 0;
      std::int32_t var2 = 0;
      int read_count = 0;
    };

    // What a variable slot a write instruction touches. Only the forms needed by the dead-store
    // peephole are described; everything else is conservatively "not pure".
    [[nodiscard]] VarWrite DescribeWrite(const Instruction& ins) noexcept {
      VarWrite w;
      switch (ins.opcode()) {
      case AngelScript::asBC_SetV4:
      case AngelScript::asBC_SetV1:
      case AngelScript::asBC_SetV2:
        w.pure = true;
        w.writes = true;
        w.read_count = 0;
        w.var = ins.var0();
        w.width = 4;
        return w;
      case AngelScript::asBC_SetV8:
        w.pure = true;
        w.writes = true;
        w.read_count = 0;
        w.var = ins.var0();
        w.width = 8;
        return w;
      case AngelScript::asBC_CpyVtoV4:
        w.pure = true;
        w.writes = true;
        w.var = ins.var0();
        w.width = 4;
        w.var1 = ins.var1();
        w.read_count = 1;
        return w;
      case AngelScript::asBC_CpyVtoV8:
        w.pure = true;
        w.writes = true;
        w.var = ins.var0();
        w.width = 8;
        w.var1 = ins.var1();
        w.read_count = 1;
        return w;
      case AngelScript::asBC_CpyGtoV4:
      case AngelScript::asBC_CpyRtoV4:
        w.pure = true;
        w.writes = true;
        w.var = ins.var0();
        w.width = 4;
        w.read_count = 0;
        return w;
      case AngelScript::asBC_CpyRtoV8:
        w.pure = true;
        w.writes = true;
        w.var = ins.var0();
        w.width = 8;
        w.read_count = 0;
        return w;
      case AngelScript::asBC_ADDIi:
      case AngelScript::asBC_SUBIi:
      case AngelScript::asBC_MULIi:
        w.writes = true;
        w.var = ins.var0();
        w.width = 4;
        w.var1 = ins.var1();
        w.read_count = 1;
        return w;
      case AngelScript::asBC_ADDi:
      case AngelScript::asBC_SUBi:
      case AngelScript::asBC_MULi:
      case AngelScript::asBC_BAND:
      case AngelScript::asBC_BOR:
      case AngelScript::asBC_BXOR:
      case AngelScript::asBC_BSLL:
      case AngelScript::asBC_BSRL:
      case AngelScript::asBC_BSRA:
        w.writes = true;
        w.var = ins.var0();
        w.width = 4;
        w.var1 = ins.var1();
        w.var2 = ins.var2();
        w.read_count = 2;
        return w;
      case AngelScript::asBC_ADDi64:
      case AngelScript::asBC_SUBi64:
      case AngelScript::asBC_MULi64:
      case AngelScript::asBC_BAND64:
      case AngelScript::asBC_BOR64:
      case AngelScript::asBC_BXOR64:
      case AngelScript::asBC_BSLL64:
      case AngelScript::asBC_BSRL64:
      case AngelScript::asBC_BSRA64:
        w.writes = true;
        w.var = ins.var0();
        w.width = 8;
        w.var1 = ins.var1();
        w.var2 = ins.var2();
        w.read_count = 2;
        return w;
      default:
        return w;
      }
    }

    [[nodiscard]] bool WriteReadsVar(const VarWrite& w, std::int32_t var) noexcept {
      if (w.read_count >= 1 && w.var1 == var)
        return true;
      if (w.read_count >= 2 && w.var2 == var)
        return true;
      return false;
    }

    // Replaces a pure write that the very next instruction overwrites without reading with a
    // self-copy. The JIT elides self-copies, and the interpreter sees an idempotent write.
    void EliminateDeadStores(ByteCode* code, const std::vector<Decoded>& instructions) {
      for (std::size_t i = 0; i + 1 < instructions.size(); ++i) {
        const auto& first = instructions[i];
        const auto& second = instructions[i + 1];
        if (first.offset + first.size != second.offset || first.size != 2)
          continue;
        if (first.opcode != AngelScript::asBC_SetV4 && first.opcode != AngelScript::asBC_CpyVtoV4 &&
            first.opcode != AngelScript::asBC_CpyVtoV8 && first.opcode != AngelScript::asBC_CpyGtoV4 &&
            first.opcode != AngelScript::asBC_CpyRtoV4 && first.opcode != AngelScript::asBC_CpyRtoV8)
          continue;

        const Instruction a(code + first.offset);
        const Instruction b(code + second.offset);
        const auto writes_a = DescribeWrite(a);
        const auto writes_b = DescribeWrite(b);
        if (!writes_a.pure || !writes_a.writes || !writes_b.writes)
          continue;
        if (writes_b.var != writes_a.var || writes_b.width != writes_a.width)
          continue;
        if (WriteReadsVar(writes_b, writes_a.var))
          continue;
        // The second instruction must not depend on a side effect of the first; the first was checked
        // pure, so replacing it with a self-copy of the same slot is safe.
        WriteSelfCopy(code + first.offset, writes_a.var, writes_a.width == 8);
      }
    }

    void ThreadJumps(ByteCode* code, const std::vector<Decoded>& instructions,
                     const std::vector<std::int32_t>& index_by_offset) {
      for (const auto& instruction : instructions) {
        if (!IsBranch(instruction.opcode))
          continue;
        ByteCode* at = code + instruction.offset;
        const auto next = static_cast<std::int64_t>(instruction.offset) + instruction.size;
        std::int64_t target = next + asBC_INTARG(at);

        std::int64_t resolved = target;
        for (int hops = 0; hops < 16; ++hops) {
          if (resolved < 0)
            break;
          if (resolved >= static_cast<std::int64_t>(index_by_offset.size()))
            break;
          const auto target_index = index_by_offset[static_cast<std::size_t>(resolved)];
          if (target_index < 0)
            break;
          const auto& target_instruction = instructions[static_cast<std::size_t>(target_index)];
          if (target_instruction.opcode != AngelScript::asBC_JMP)
            break;
          const Instruction jmp(code + target_instruction.offset);
          const auto jmp_next = static_cast<std::int64_t>(target_instruction.offset) + target_instruction.size;
          const auto next_target = jmp_next + jmp.displacement();
          if (next_target == resolved)
            break;
          resolved = next_target;
        }
        if (resolved != target)
          asBC_INTARG(at) = static_cast<std::int32_t>(resolved - next);
      }
    }
  } // namespace

  void OptimizeByteCode(AngelScript::asIScriptFunction* func) noexcept {    if (func == nullptr)
      return;

    AngelScript::asUINT length_dwords = 0;
    ByteCode* code = func->GetByteCode(&length_dwords);
    if (code == nullptr || length_dwords == 0)
      return;

    const auto length = static_cast<std::uint32_t>(length_dwords);
    thread_local std::vector<Decoded> instructions;
    instructions.clear();
    instructions.reserve(64);
    bool has_branch = false;

    for (std::uint32_t pc = 0; pc < length;) {
      const Instruction ins(code + pc);
      const auto size = static_cast<std::uint32_t>(ins.size());
      if (size == 0 || pc + size > length)
        return;
      if (static_cast<std::uint32_t>(ins.opcode()) >= AngelScript::asBC_MAXBYTECODE)
        return;
      if (ins.opcode() == AngelScript::asBC_JMPP)
        return; // switch tables index following JMPs by selector; leave entirely alone
      has_branch = has_branch || IsBranch(ins.opcode());
      instructions.push_back({pc, size, ins.opcode()});
      pc += size;
    }
    if (instructions.empty())
      return;

    EliminateDeadStores(code, instructions);

    thread_local std::vector<std::int32_t> index_by_offset;
    index_by_offset.assign(length, -1);
    for (std::size_t i = 0; i < instructions.size(); ++i)
      index_by_offset[instructions[i].offset] = static_cast<std::int32_t>(i);

    // Validate branch targets before mutating anything; a malformed target means the function is not
    // in the shape this pass understands.
    if (has_branch) {
      for (const auto& instruction : instructions) {
        if (!IsBranch(instruction.opcode))
          continue;
        const Instruction ins(code + instruction.offset);
        const auto next = static_cast<std::int64_t>(instruction.offset) + instruction.size;
        const auto target = next + ins.displacement();
        if (target < 0 || target >= static_cast<std::int64_t>(length) ||
            index_by_offset[static_cast<std::size_t>(target)] < 0)
          return;
      }
    }

    std::unordered_set<std::int32_t> named_vars;
    if (const auto* script_func = static_cast<const AngelScript::asCScriptFunction*>(func);
        script_func->scriptData != nullptr) {
      const auto& vars = script_func->scriptData->variables;
      named_vars.reserve(static_cast<std::size_t>(vars.GetLength()));
      for (AngelScript::asUINT i = 0; i < vars.GetLength(); ++i) {
        if (vars[i] != nullptr) {
          const auto* name = vars[i]->name.AddressOf();
          if (name != nullptr && name[0] != '\0')
            named_vars.insert(static_cast<std::int32_t>(vars[i]->stackOffset));
        }
      }
    }
    CoalesceCopies(code, instructions, index_by_offset, named_vars);

    if (!has_branch)
      return;

    ThreadJumps(code, instructions, index_by_offset);
  }

} // namespace base::asjit
