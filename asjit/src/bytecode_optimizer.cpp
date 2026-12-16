//
// Created by X-ray on 13/09/2026.
//

#include "bytecode_optimizer.hpp"

#include "bytecode.hpp"

#include <cstdint>
#include <map>
#include <vector>

namespace base::asjit {
  namespace {
    [[nodiscard]] bool IsConditionalBranch(AngelScript::asEBCInstr opcode) noexcept {
      switch (opcode) {
      case AngelScript::asBC_JZ:
      case AngelScript::asBC_JNZ:
      case AngelScript::asBC_JS:
      case AngelScript::asBC_JNS:
      case AngelScript::asBC_JP:
      case AngelScript::asBC_JNP:
      case AngelScript::asBC_JLowZ:
      case AngelScript::asBC_JLowNZ:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsBranch(AngelScript::asEBCInstr opcode) noexcept {
      return opcode == AngelScript::asBC_JMP || IsConditionalBranch(opcode);
    }

    struct Decoded {
      std::uint32_t offset = 0;
      std::uint32_t size = 0;
      AngelScript::asEBCInstr opcode = AngelScript::asBC_PopPtr;
    };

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
                     const std::map<std::uint32_t, std::size_t>& index_by_offset) {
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
          const auto it = index_by_offset.find(static_cast<std::uint32_t>(resolved));
          if (it == index_by_offset.end())
            break;
          const auto& target_instruction = instructions[it->second];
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

  void OptimizeByteCode(AngelScript::asIScriptFunction* func) noexcept {
    if (func == nullptr)
      return;

    AngelScript::asUINT length_dwords = 0;
    ByteCode* code = func->GetByteCode(&length_dwords);
    if (code == nullptr || length_dwords == 0)
      return;

    const auto length = static_cast<std::uint32_t>(length_dwords);
    std::vector<Decoded> instructions;
    std::map<std::uint32_t, std::size_t> index_by_offset;

    for (std::uint32_t pc = 0; pc < length;) {
      const Instruction ins(code + pc);
      const auto size = static_cast<std::uint32_t>(ins.size());
      if (size == 0 || pc + size > length)
        return;
      if (static_cast<std::uint32_t>(ins.opcode()) >= AngelScript::asBC_MAXBYTECODE)
        return;
      if (ins.opcode() == AngelScript::asBC_JMPP)
        return; // switch tables index following JMPs by selector; leave entirely alone
      index_by_offset.emplace(pc, instructions.size());
      instructions.push_back({pc, size, ins.opcode()});
      pc += size;
    }
    if (instructions.empty())
      return;

    // Validate branch targets before mutating anything; a malformed target means the function is not
    // in the shape this pass understands.
    for (const auto& instruction : instructions) {
      if (!IsBranch(instruction.opcode))
        continue;
      const Instruction ins(code + instruction.offset);
      const auto next = static_cast<std::int64_t>(instruction.offset) + instruction.size;
      const auto target = next + ins.displacement();
      if (target < 0 || target >= static_cast<std::int64_t>(length))
        return;
      if (index_by_offset.find(static_cast<std::uint32_t>(target)) == index_by_offset.end())
        return;
    }

    // EliminateDeadStores(code, instructions);

    // Re-decode after the size-preserving rewrites (offsets did not change, opcodes did).
    for (auto& instruction : instructions)
      instruction.opcode = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const AngelScript::asBYTE*>(code + instruction.offset));
    ThreadJumps(code, instructions, index_by_offset);
  }

} // namespace base::asjit
