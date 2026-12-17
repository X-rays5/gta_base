//
// Created by X-ray on 13/09/2026.
//

#include "bytecode_transformer.hpp"

#include <angelscript.h>
#include <as_config.h>
#include <as_callfunc.h>
#include <as_scriptengine.h>
#include <as_scriptfunction.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "bytecode.hpp"

namespace base::asjit {
  namespace {

    using AngelScript::asDWORD;
    using AngelScript::asUINT;

    struct BcInstr {
      std::uint32_t offset = 0;
      AngelScript::asEBCInstr op = AngelScript::asBC_PopPtr;
      std::uint8_t size = 0;
      std::array<asDWORD, 4> w{};
    };

    struct Decoded {
      std::vector<BcInstr> instrs;
      std::unordered_map<std::uint32_t, std::uint32_t> offset_to_index;
      std::uint32_t length = 0;
    };

    [[nodiscard]] bool Decode(const asDWORD* code, std::uint32_t length, Decoded& out) {
      out.instrs.clear();
      out.offset_to_index.clear();
      out.length = length;
      for (std::uint32_t pc = 0; pc < length;) {
        const auto op = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const AngelScript::asBYTE*>(code + pc));
        const auto op_value = static_cast<std::uint32_t>(op);
        if (op_value >= AngelScript::asBC_MAXBYTECODE)
          return false;
        const auto& info = AngelScript::asBCInfo[op_value];
        const auto size = AngelScript::asBCTypeSize[info.type];
        if (size <= 0 || size > 4 || pc + static_cast<std::uint32_t>(size) > length)
          return false;
        BcInstr ins;
        ins.offset = pc;
        ins.op = op;
        ins.size = static_cast<std::uint8_t>(size);
        for (int i = 0; i < size; ++i)
          ins.w[i] = code[pc + static_cast<std::uint32_t>(i)];
        out.offset_to_index.emplace(pc, static_cast<std::uint32_t>(out.instrs.size()));
        out.instrs.push_back(ins);
        pc += static_cast<std::uint32_t>(size);
      }
      return true;
    }

    [[nodiscard]] bool BranchTargetOffset(const BcInstr& ins, std::uint32_t& target) {
      if (!IsBranch(ins.op))
        return false;
      const auto disp = static_cast<std::int32_t>(ins.w[1]);
      const std::int64_t value = static_cast<std::int64_t>(ins.offset) + ins.size + disp;
      if (value < 0)
        return false;
      target = static_cast<std::uint32_t>(value);
      return true;
    }

    [[nodiscard]] int16_t VarWord0(const BcInstr& ins) {
      return static_cast<int16_t>(ins.w[0] >> 16);
    }
    [[nodiscard]] int16_t VarWord1(const BcInstr& ins) {
      return static_cast<int16_t>(ins.w[1] & 0xFFFFu);
    }
    [[nodiscard]] int16_t VarWord2(const BcInstr& ins) {
      return static_cast<int16_t>(ins.w[1] >> 16);
    }
    void SetVarWord0(BcInstr& ins, int16_t value) {
      ins.w[0] = (ins.w[0] & 0xFFFFu) | (static_cast<asDWORD>(static_cast<std::uint16_t>(value)) << 16);
    }
    void SetVarWord1(BcInstr& ins, int16_t value) {
      ins.w[1] = (ins.w[1] & 0xFFFF0000u) | static_cast<std::uint16_t>(value);
    }
    void SetVarWord2(BcInstr& ins, int16_t value) {
      ins.w[1] = (ins.w[1] & 0xFFFFu) | (static_cast<asDWORD>(static_cast<std::uint16_t>(value)) << 16);
    }

    // Which encoded words of an instruction are frame-variable offsets. Returns false for an
    // instruction whose argument layout is not one the rewriter understands.
    [[nodiscard]] bool MapInstructionVars(BcInstr& ins, int delta) {
      const auto type = AngelScript::asBCInfo[static_cast<std::uint32_t>(ins.op)].type;
      const auto map = [delta](int16_t v) {
        return static_cast<int16_t>(static_cast<int>(v) + delta);
      };
      switch (type) {
      case AngelScript::asBCTYPE_NO_ARG:
      case AngelScript::asBCTYPE_DW_ARG:
      case AngelScript::asBCTYPE_QW_ARG:
      case AngelScript::asBCTYPE_DW_DW_ARG:
      case AngelScript::asBCTYPE_QW_DW_ARG:
        return true;
      case AngelScript::asBCTYPE_rW_ARG:
      case AngelScript::asBCTYPE_wW_ARG:
        SetVarWord0(ins, map(VarWord0(ins)));
        return true;
      case AngelScript::asBCTYPE_rW_DW_ARG:
      case AngelScript::asBCTYPE_wW_DW_ARG:
      case AngelScript::asBCTYPE_wW_QW_ARG:
      case AngelScript::asBCTYPE_rW_QW_ARG:
        SetVarWord0(ins, map(VarWord0(ins)));
        return true;
      case AngelScript::asBCTYPE_wW_rW_ARG:
      case AngelScript::asBCTYPE_rW_rW_ARG:
        SetVarWord0(ins, map(VarWord0(ins)));
        SetVarWord1(ins, map(VarWord1(ins)));
        return true;
      case AngelScript::asBCTYPE_wW_rW_rW_ARG:
        SetVarWord0(ins, map(VarWord0(ins)));
        SetVarWord1(ins, map(VarWord1(ins)));
        SetVarWord2(ins, map(VarWord2(ins)));
        return true;
      case AngelScript::asBCTYPE_wW_rW_DW_ARG:
        SetVarWord0(ins, map(VarWord0(ins)));
        SetVarWord1(ins, map(VarWord1(ins)));
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool IsUnsupportedOpcode(AngelScript::asEBCInstr op) {
      switch (op) {
      case AngelScript::asBC_ALLOC:
      case AngelScript::asBC_FREE:
      case AngelScript::asBC_REFCPY:
      case AngelScript::asBC_RefCpyV:
      case AngelScript::asBC_Cast:
      case AngelScript::asBC_LOADOBJ:
      case AngelScript::asBC_STOREOBJ:
      case AngelScript::asBC_GETOBJ:
      case AngelScript::asBC_GETOBJREF:
      case AngelScript::asBC_GETREF:
      case AngelScript::asBC_VAR:
      case AngelScript::asBC_COPY:
      case AngelScript::asBC_CALLBND:
      case AngelScript::asBC_CallPtr:
      case AngelScript::asBC_CALLINTF:
      case AngelScript::asBC_STR:
      case AngelScript::asBC_Thiscall1:
      case AngelScript::asBC_LoadRObjR:
      case AngelScript::asBC_LoadVObjR:
      case AngelScript::asBC_CHKREF:
      case AngelScript::asBC_ChkRefS:
      case AngelScript::asBC_ChkNullS:
      case AngelScript::asBC_ChkNullV:
      case AngelScript::asBC_RDSPtr:
      case AngelScript::asBC_SwapPtr:
      case AngelScript::asBC_ADDSi:
      case AngelScript::asBC_AllocMem:
      case AngelScript::asBC_SetListSize:
      case AngelScript::asBC_SetListType:
      case AngelScript::asBC_PshListElmnt:
      case AngelScript::asBC_RET:
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] int SystemCallPopDwords(const AngelScript::asCScriptFunction* func) {
      if (func == nullptr || func->sysFuncIntf == nullptr)
        return -1;
      const auto* sys = func->sysFuncIntf;
      if (sys->callConv == AngelScript::ICC_GENERIC_FUNC || sys->callConv == AngelScript::ICC_GENERIC_METHOD)
        return -1;
      if (func->IsVariadic())
        return -1;
      int pop = sys->paramSize;
      if (sys->callConv >= AngelScript::ICC_THISCALL && sys->auxiliary == nullptr)
        pop += static_cast<int>(AS_PTR_SIZE);
      if (func->DoesReturnOnStack())
        pop += static_cast<int>(AS_PTR_SIZE);
      return pop;
    }

    [[nodiscard]] bool ScriptCallPopDwords(const AngelScript::asCScriptFunction* func, int& pop) {
      if (func == nullptr)
        return false;
      if (func->scriptData == nullptr) {
        if (func->funcType != AngelScript::asFUNC_VIRTUAL)
          return false;
        pop = 0;
        for (asUINT fi = 0; fi < func->parameterTypes.GetLength(); ++fi)
          pop += func->parameterTypes[fi].GetSizeOnStackDWords();
        if (func->objectType != nullptr)
          pop += static_cast<int>(AS_PTR_SIZE);
        if (func->DoesReturnOnStack())
          pop += static_cast<int>(AS_PTR_SIZE);
        return true;
      }
      if (func->funcType != AngelScript::asFUNC_SCRIPT && func->funcType != AngelScript::asFUNC_VIRTUAL)
        return false;
      const auto& code = func->scriptData->byteCode;
      const auto len = static_cast<std::uint32_t>(code.GetLength());
      const asDWORD* raw = code.AddressOf();
      bool found = false;
      int value = 0;
      for (std::uint32_t pc = 0; pc < len;) {
        const auto op = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const AngelScript::asBYTE*>(raw + pc));
        if (static_cast<std::uint32_t>(op) >= AngelScript::asBC_MAXBYTECODE)
          return false;
        const auto size = AngelScript::asBCTypeSize[AngelScript::asBCInfo[static_cast<std::uint32_t>(op)].type];
        if (size <= 0 || pc + static_cast<std::uint32_t>(size) > len)
          return false;
        if (op == AngelScript::asBC_RET) {
          const asDWORD* ret_ptr = raw + pc;
          const int w = static_cast<int>(asBC_WORDARG0(ret_ptr));
          if (found && w != value)
            return false;
          value = w;
          found = true;
        }
        pc += static_cast<std::uint32_t>(size);
      }
      if (!found)
        return false;
      pop = value;
      return true;
    }

    struct DepthInfo {
      std::vector<int> depth;
      int max_depth = 0;
    };

    [[nodiscard]] bool SimulateDepths(const Decoded& decoded, AngelScript::asCScriptEngine* engine, DepthInfo& out) {
      const std::size_t n = decoded.instrs.size();
      if (n == 0)
        return false;
      out.depth.assign(n, -1);
      out.max_depth = 0;
      std::vector<std::uint32_t> work;
      work.reserve(n);
      const auto set_depth = [&](std::uint32_t index, int d) {
        if (out.depth[index] == -1) {
          out.depth[index] = d;
          work.push_back(index);
          if (d > out.max_depth)
            out.max_depth = d;
        } else if (out.depth[index] != d) {
          return false;
        }
        return true;
      };
      out.depth[0] = 0;
      work.push_back(0);
      while (!work.empty()) {
        const std::uint32_t index = work.back();
        work.pop_back();
        const auto& ins = decoded.instrs[index];
        const int d = out.depth[index];
        if (ins.op == AngelScript::asBC_RET)
          continue;

        int inc = AngelScript::asBCInfo[static_cast<std::uint32_t>(ins.op)].stackInc;
        if (inc == 0xFFFF) {
          if (ins.op == AngelScript::asBC_CALL || ins.op == AngelScript::asBC_CALLINTF) {
            const int id = static_cast<std::int32_t>(ins.w[1]);
            if (id < 0 || static_cast<asUINT>(id) >= engine->scriptFunctions.GetLength())
              return false;
            int pop = 0;
            if (!ScriptCallPopDwords(engine->scriptFunctions[static_cast<asUINT>(id)], pop))
              return false;
            inc = -pop;
          } else if (ins.op == AngelScript::asBC_CALLSYS) {
            const int id = static_cast<std::int32_t>(ins.w[1]);
            if (id < 0 || static_cast<asUINT>(id) >= engine->scriptFunctions.GetLength())
              return false;
            const int pop = SystemCallPopDwords(engine->scriptFunctions[static_cast<asUINT>(id)]);
            if (pop < 0)
              return false;
            inc = -pop;
          } else {
            return false;
          }
        }

        if (IsBranch(ins.op)) {
          std::uint32_t target = 0;
          if (!BranchTargetOffset(ins, target))
            return false;
          const auto it = decoded.offset_to_index.find(target);
          if (it == decoded.offset_to_index.end())
            return false;
          if (!set_depth(it->second, d))
            return false;
          if (ins.op != AngelScript::asBC_JMP) {
            if (index + 1 >= n)
              return false;
            if (!set_depth(index + 1, d))
              return false;
          }
          continue;
        }

        if (index + 1 >= n)
          return false;
        const int next = d + inc;
        if (next < 0)
          return false;
        if (!set_depth(index + 1, next))
          return false;
      }
      return true;
    }

    [[nodiscard]] bool IsScalarType(const AngelScript::asCDataType& dt) {
      if (dt.IsObject() || dt.IsFuncdef() || dt.IsReference())
        return false;
      if (dt.GetTokenType() == AngelScript::ttQuestion || dt.GetTokenType() == AngelScript::ttVoid)
        return false;
      return true;
    }

    // Checks that a function's body can be copied into a caller: scalar parameters/variables, no
    // exception tables or object metadata, and only instructions whose variable operands are
    // straightforward frame offsets.
    [[nodiscard]] bool AnalyzeInlinableCallee(const AngelScript::asCScriptFunction* callee, int& arg_words,
                                             int& ret_pop, Decoded& decoded) {
      if (callee == nullptr || callee->scriptData == nullptr || callee->funcType != AngelScript::asFUNC_SCRIPT)
        return false;
      if (callee->objectType != nullptr || callee->IsVariadic())
        return false;
      if (callee->scriptData->tryCatchInfo.GetLength() != 0)
        return false;
      if (callee->scriptData->objVariableInfo.GetLength() != 0)
        return false;
      if (callee->scriptData->sectionIdxs.GetLength() != 0)
        return false;

      const auto& ret = callee->returnType;
      if (ret.IsObject() || ret.IsFuncdef() || ret.IsReference() || ret.GetTokenType() == AngelScript::ttQuestion ||
          callee->DoesReturnOnStack())
        return false;

      arg_words = 0;
      for (asUINT i = 0; i < callee->parameterTypes.GetLength(); ++i) {
        const auto& dt = callee->parameterTypes[i];
        const bool reference_param = dt.IsReference();
        if (!IsScalarType(dt) && !reference_param)
          return false;
        arg_words += dt.GetSizeOnStackDWords();
      }
      const auto variable_space = static_cast<int>(callee->scriptData->variableSpace);
      for (asUINT i = 0; i < callee->scriptData->variables.GetLength(); ++i) {
        const auto* var = callee->scriptData->variables[i];
        const bool reference_slot = var->type.IsReference();
        if ((var->onHeap && !reference_slot) || (!IsScalarType(var->type) && !reference_slot))
          return false;
        if (var->stackOffset > variable_space || var->stackOffset < -(arg_words))
          return false;
      }

      const auto& code = callee->scriptData->byteCode;
      if (!Decode(code.AddressOf(), static_cast<std::uint32_t>(code.GetLength()), decoded))
        return false;
      ret_pop = -1;
      for (const auto& ins : decoded.instrs) {
        if (ins.op == AngelScript::asBC_RET) {
          const asDWORD* ret_ptr = ins.w.data();
          const int w = static_cast<int>(asBC_WORDARG0(ret_ptr));
          if (ret_pop != -1 && ret_pop != w)
            return false;
          ret_pop = w;
          continue;
        }
        if (IsUnsupportedOpcode(ins.op))
          return false;
        const auto type = AngelScript::asBCInfo[static_cast<std::uint32_t>(ins.op)].type;
        if (ins.op != AngelScript::asBC_LoadThisR &&
            (type == AngelScript::asBCTYPE_W_ARG || type == AngelScript::asBCTYPE_wW_W_ARG ||
             type == AngelScript::asBCTYPE_W_DW_ARG || type == AngelScript::asBCTYPE_rW_W_DW_ARG ||
             type == AngelScript::asBCTYPE_rW_DW_DW_ARG || type == AngelScript::asBCTYPE_INFO))
          return false;
        if (IsBranch(ins.op)) {
          std::uint32_t target = 0;
          if (!BranchTargetOffset(ins, target) || decoded.offset_to_index.find(target) == decoded.offset_to_index.end())
            return false;
        }
      }
      if (ret_pop != arg_words)
        return false;
      return true;
    }

    [[nodiscard]] bool FunctionGraphUnsafe(const AngelScript::asCScriptEngine* engine, int start_id, int forbidden_id) {
      std::unordered_set<int> visiting;
      std::unordered_set<int> done;

      const auto dfs = [&](auto&& self, int id) -> bool {
        if (forbidden_id >= 0 && id == forbidden_id)
          return true;
        if (visiting.contains(id))
          return true; // a cycle reachable from the callee would recurse forever
        if (done.contains(id))
          return false;
        if (id < 0 || static_cast<asUINT>(id) >= engine->scriptFunctions.GetLength())
          return false;
        const auto* fn = engine->scriptFunctions[static_cast<asUINT>(id)];
        if (fn == nullptr || fn->scriptData == nullptr)
          return false;
        visiting.insert(id);
        const auto& code = fn->scriptData->byteCode;
        const auto len = static_cast<std::uint32_t>(code.GetLength());
        const asDWORD* raw = code.AddressOf();
        for (std::uint32_t pc = 0; pc < len;) {
          const auto op = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const AngelScript::asBYTE*>(raw + pc));
          if (static_cast<std::uint32_t>(op) >= AngelScript::asBC_MAXBYTECODE)
            break;
          const auto sz = AngelScript::asBCTypeSize[AngelScript::asBCInfo[static_cast<std::uint32_t>(op)].type];
          if (sz <= 0 || pc + static_cast<std::uint32_t>(sz) > len)
            break;
          if (op == AngelScript::asBC_CALL) {
            const int target = static_cast<std::int32_t>(raw[pc + 1]);
            if (self(self, target)) {
              visiting.erase(id);
              return true;
            }
          }
          pc += static_cast<std::uint32_t>(sz);
        }
        visiting.erase(id);
        done.insert(id);
        return false;
      };
      return dfs(dfs, start_id);
    }

    struct OutNode {
      BcInstr ins;
      int branch_label = -1;
      std::uint32_t old_offset = 0xFFFFFFFFu;
    };

    [[nodiscard]] bool InlinePass(AngelScript::asCScriptFunction* func, AngelScript::asCScriptEngine* engine,
                                   int depth_guard = 0) {
      if (depth_guard > 4)
        return false;
      (void)depth_guard;

      auto& data = *func->scriptData;
      const auto old_vs = static_cast<int>(data.variableSpace);
      const auto old_len = static_cast<std::uint32_t>(data.byteCode.GetLength());
      const asDWORD* old_raw = data.byteCode.AddressOf();
      if (old_raw == nullptr || old_len == 0)
        return false;
      if (data.tryCatchInfo.GetLength() != 0 || data.sectionIdxs.GetLength() != 0)
        return false;

      Decoded caller;
      if (!Decode(old_raw, old_len, caller))
        return false;
      DepthInfo caller_depths;
      if (!SimulateDepths(caller, engine, caller_depths))
        return false;
      if (data.variableSpace > 32767 || func->GetSpaceNeededForArguments() > 32767)
        return false;

      struct Plan {
        std::uint32_t call_index = 0;
        const AngelScript::asCScriptFunction* callee = nullptr;
        Decoded decoded;
        int arg_words = 0;
        int callee_vs = 0;
        int shift = 0;
        int save_offset = 0;
        int fresh = 0;
      };
      std::vector<Plan> plans;
      int total_fresh = 0;

      plans.clear();
      total_fresh = 0;
      for (std::uint32_t i = 0; i < caller.instrs.size(); ++i) {
        const auto& ins = caller.instrs[i];
        if (ins.op != AngelScript::asBC_CALL)
          continue;
        if (caller_depths.depth[i] < 0)
          continue;
        const int id = static_cast<std::int32_t>(ins.w[1]);
        if (id < 0 || static_cast<asUINT>(id) >= engine->scriptFunctions.GetLength())
          return false;
        const auto* callee = engine->scriptFunctions[static_cast<asUINT>(id)];
        if (callee == nullptr || callee == func)
          continue;
        if (callee->scriptData == nullptr ||
            callee->scriptData->scriptSectionIdx != func->scriptData->scriptSectionIdx)
          continue;
        Plan plan;
        plan.call_index = i;
        plan.callee = callee;
        int arg_words = 0;
        int ret_pop = 0;
        if (!AnalyzeInlinableCallee(callee, arg_words, ret_pop, plan.decoded))
          continue;
        if (arg_words != ret_pop)
          continue;
        if (caller_depths.depth[i] < arg_words)
          continue;
        // Builtin inlining would recurse; reject functions whose call graph reaches this caller or
        // contains a cycle back to themselves.
        if (FunctionGraphUnsafe(engine, id, func->id))
          continue;
        plan.arg_words = arg_words;
        plan.callee_vs = static_cast<int>(callee->scriptData->variableSpace);
        plan.fresh = plan.arg_words + plan.callee_vs + 2;
        if (total_fresh + plan.fresh + old_vs > 30000)
          continue;
        plan.shift = old_vs + total_fresh + plan.arg_words;
        plan.save_offset = plan.shift + plan.callee_vs + 2;
        total_fresh += plan.fresh;
        plans.push_back(std::move(plan));
      }
      if (plans.empty())
        return false;

      const int new_vs = old_vs + total_fresh;
      if (new_vs > 32760)
        return false;

      // Label allocation.
      std::vector<int> caller_labels(caller.instrs.size(), -1);
      int label_count = 0;
      for (auto& l : caller_labels)
        l = label_count++;
      std::vector<int> label_node;
      label_node.resize(static_cast<std::size_t>(label_count), -1);
      const auto alloc_label = [&]() -> int {
        label_node.push_back(-1);
        return static_cast<int>(label_node.size()) - 1;
      };

      std::vector<OutNode> out;
      out.reserve(caller.instrs.size() * 2);
      struct LineRecord {
        int label = -1;
        int node = -1;
        int line = 0;
      };
      std::vector<LineRecord> callee_line_records;

      const auto emit = [&](const BcInstr& ins, int branch_label = -1, std::uint32_t old_offset = 0xFFFFFFFFu) -> int {
        OutNode node;
        node.ins = ins;
        node.branch_label = branch_label;
        node.old_offset = old_offset;
        out.push_back(node);
        return static_cast<int>(out.size()) - 1;
      };

      const auto make_no_arg = [](AngelScript::asEBCInstr op) {
        BcInstr ins;
        ins.op = op;
        ins.size = 1;
        ins.w[0] = static_cast<asDWORD>(op);
        return ins;
      };
      const auto make_var_arg = [](AngelScript::asEBCInstr op, int var) {
        BcInstr ins;
        ins.op = op;
        ins.size = 1;
        ins.w[0] = static_cast<asDWORD>(op) |
                   (static_cast<asDWORD>(static_cast<std::uint16_t>(var)) << 16);
        return ins;
      };
      const auto make_jmp = []() {
        BcInstr ins;
        ins.op = AngelScript::asBC_JMP;
        ins.size = 2;
        ins.w[0] = static_cast<asDWORD>(AngelScript::asBC_JMP);
        ins.w[1] = 0;
        return ins;
      };

      std::unordered_map<std::uint32_t, std::size_t> plan_by_call;
      for (std::size_t pi = 0; pi < plans.size(); ++pi)
        plan_by_call.emplace(plans[pi].call_index, pi);

      const auto parse_callee_branch_target = [&](const Plan& plan, const BcInstr& ins) -> int {
        std::uint32_t target = 0;
        if (!BranchTargetOffset(ins, target))
          return -1;
        const auto it = plan.decoded.offset_to_index.find(target);
        if (it == plan.decoded.offset_to_index.end())
          return -1;
        return static_cast<int>(it->second);
      };

      for (std::uint32_t i = 0; i < caller.instrs.size(); ++i) {
        const auto& ins = caller.instrs[i];
        label_node[static_cast<std::size_t>(caller_labels[i])] = static_cast<int>(out.size());

        const auto pit = plan_by_call.find(i);
        if (pit == plan_by_call.end()) {
          BcInstr copy = ins;
          int branch_label = -1;
          if (IsBranch(copy.op)) {
            std::uint32_t target = 0;
            if (!BranchTargetOffset(copy, target))
              return false;
            const auto it = caller.offset_to_index.find(target);
            if (it == caller.offset_to_index.end())
              return false;
            branch_label = caller_labels[it->second];
            copy.w[1] = 0;
          } else if (copy.op == AngelScript::asBC_JitEntry) {
            copy.w[1] = 0;
            copy.w[2] = 0;
          }
          emit(copy, branch_label, ins.offset);
          continue;
        }

        const Plan& plan = plans[pit->second];
        const auto& callee_instrs = plan.decoded.instrs;
        std::vector<int> callee_labels(callee_instrs.size(), -1);
        for (auto& l : callee_labels)
          l = alloc_label();
        const int end_label = alloc_label();

        // Save the caller's value register across the argument copies, restoring it before the body.
        emit(make_var_arg(AngelScript::asBC_CpyRtoV8, plan.save_offset));
        const int call_depth = caller_depths.depth[i];
        const auto& params = plan.callee->parameterTypes;
        int stack_pos = 0;
        for (asUINT p = 0; p < params.GetLength(); ++p) {
          const auto& dt = params[p];
          const int size_dwords = dt.GetSizeOnStackDWords();
          const int offset = stack_pos;
          stack_pos -= size_dwords;
          const int src_slot = new_vs + call_depth + offset;
          const int dst_slot = offset + plan.shift;
          if (src_slot > 32760 || dst_slot > 32760 || src_slot < -32760 || dst_slot < -32760)
            return false;
          emit(make_var_arg(AngelScript::asBC_LDV, src_slot));
          emit(make_var_arg(size_dwords >= 2 ? AngelScript::asBC_RDR8 : AngelScript::asBC_RDR4, dst_slot));
        }
        emit(make_var_arg(AngelScript::asBC_CpyVtoR8, plan.save_offset));

        // Pop the caller's argument block (the inlined body expects the pre-push stack height).
        int pop = plan.arg_words;
        while (pop >= 2) {
          emit(make_no_arg(AngelScript::asBC_PopPtr));
          pop -= 2;
        }
        if (pop == 1) {
          BcInstr push = make_no_arg(AngelScript::asBC_PshC4);
          push.size = 2;
          push.w[1] = 0;
          emit(push);
          emit(make_no_arg(AngelScript::asBC_PopPtr));
        }

        // PrepareScriptFunction calls the line callback once on function entry when a line callback
        // is installed. Keep that callback point before the inlined body so callback counts match.
        {
          const int suspend_node = emit(make_no_arg(AngelScript::asBC_SUSPEND));
          int first_line = 0;
          const auto& lines = plan.callee->scriptData->lineNumbers;
          if (lines.GetLength() >= 2)
            first_line = lines[1];
          callee_line_records.push_back({-1, suspend_node, first_line});
        }

        for (std::size_t k = 0; k < callee_instrs.size(); ++k) {
          label_node[static_cast<std::size_t>(callee_labels[k])] = static_cast<int>(out.size());
          BcInstr copy = callee_instrs[k];
          if (copy.op == AngelScript::asBC_RET) {
            BcInstr jmp = make_jmp();
            emit(jmp, end_label, 0xFFFFFFFFu);
            continue;
          }
          if (IsBranch(copy.op)) {
            const int target_index = parse_callee_branch_target(plan, copy);
            if (target_index < 0)
              return false;
            copy.w[1] = 0;
            emit(copy, callee_labels[static_cast<std::size_t>(target_index)], 0xFFFFFFFFu);
            continue;
          }
          if (copy.op == AngelScript::asBC_JitEntry) {
            copy.w[1] = 0;
            copy.w[2] = 0;
            emit(copy, -1, 0xFFFFFFFFu);
            continue;
          }
          if (copy.op == AngelScript::asBC_LoadThisR) {
            const std::int16_t member_offset = VarWord0(copy);
            BcInstr as_ref;
            as_ref.op = AngelScript::asBC_LoadRObjR;
            as_ref.size = 3;
            as_ref.w[0] = static_cast<asDWORD>(AngelScript::asBC_LoadRObjR) |
                          (static_cast<asDWORD>(static_cast<std::uint16_t>(plan.shift)) << 16);
            as_ref.w[1] = static_cast<asDWORD>(static_cast<std::uint16_t>(member_offset));
            as_ref.w[2] = 0;
            emit(as_ref, -1, 0xFFFFFFFFu);
            continue;
          }
          if (copy.op == AngelScript::asBC_LDV && VarWord0(copy) > plan.callee_vs) {
            // Arithmetic-stack slot constants from an already-inlined callee are relative to that
            // callee's frame, not frame variables; rebase them onto this call's stack depth.
            const int base_depth = caller_depths.depth[i] - plan.arg_words;
            const int new_slot = new_vs + base_depth + (static_cast<int>(VarWord0(copy)) - plan.callee_vs);
            if (new_slot > 32760 || new_slot < -32760)
              return false;
            SetVarWord0(copy, static_cast<int16_t>(new_slot));
          } else if (!MapInstructionVars(copy, plan.shift)) {
            return false;
          }
          if (copy.op == AngelScript::asBC_JitEntry)
            copy.w[1] = copy.w[2] = 0;
          emit(copy, -1, 0xFFFFFFFFu);
        }
        label_node[static_cast<std::size_t>(end_label)] = static_cast<int>(out.size());

        const auto& callee_lines = plan.callee->scriptData->lineNumbers;
        for (asUINT n = 0; n + 1 < callee_lines.GetLength(); n += 2) {
          const auto it = plan.decoded.offset_to_index.find(static_cast<std::uint32_t>(callee_lines[n]));
          if (it == plan.decoded.offset_to_index.end())
            continue;
          callee_line_records.push_back(
              {callee_labels[it->second], -1, callee_lines[n + 1]});
        }
      }

      // Layout.
      std::vector<std::uint32_t> node_offset(out.size() + 1, 0);
      for (std::size_t i = 0; i < out.size(); ++i)
        node_offset[i + 1] = node_offset[i] + out[i].ins.size;
      const std::uint32_t new_len = node_offset.back();
      for (std::size_t i = 0; i < out.size(); ++i) {
        auto& node = out[i];
        if (node.branch_label < 0)
          continue;
        const int target_node = label_node[static_cast<std::size_t>(node.branch_label)];
        if (target_node < 0)
          return false;
        const std::int64_t disp = static_cast<std::int64_t>(node_offset[static_cast<std::size_t>(target_node)]) -
                                  static_cast<std::int64_t>(node_offset[i] + node.ins.size);
        node.ins.w[1] = static_cast<asDWORD>(static_cast<std::int32_t>(disp));
      }

      std::vector<asDWORD> new_code(new_len);
      for (std::size_t i = 0; i < out.size(); ++i) {
        std::memcpy(&new_code[node_offset[i]], out[i].ins.w.data(), out[i].ins.size * sizeof(asDWORD));
      }

      // Verify the rewritten stream still has consistent stack depths and compute its stack need.
      Decoded check;
      if (!Decode(new_code.data(), new_len, check))
        return false;
      DepthInfo final_depths;
      if (!SimulateDepths(check, engine, final_depths))
        return false;

      // Metadata mapping: old caller instruction positions -> labels -> new offsets.
      std::vector<std::uint32_t> caller_old_to_new(caller.instrs.size(), 0);
      for (std::size_t i = 0; i < caller.instrs.size(); ++i) {
        const int target_node = label_node[static_cast<std::size_t>(caller_labels[i])];
        if (target_node < 0)
          return false;
        caller_old_to_new[i] = node_offset[static_cast<std::size_t>(target_node)];
      }
      const auto map_caller_pos = [&](std::uint32_t pos) -> std::uint32_t {
        const auto it = caller.offset_to_index.find(pos);
        if (it != caller.offset_to_index.end())
          return caller_old_to_new[it->second];
        // Boundary metadata (e.g. block ends) can point between instructions: map to the next
        // instruction's new offset, or the end of the function.
        for (const auto& ins : caller.instrs) {
          if (ins.offset >= pos)
            return caller_old_to_new[caller.offset_to_index.at(ins.offset)];
        }
        return new_len;
      };

      struct LineEntry {
        std::uint32_t pos;
        int line;
        int priority;
      };
      std::vector<LineEntry> line_entries;
      line_entries.reserve(static_cast<std::size_t>(data.lineNumbers.GetLength() / 2) + callee_line_records.size());
      for (asUINT n = 0; n + 1 < data.lineNumbers.GetLength(); n += 2) {
        line_entries.push_back({map_caller_pos(static_cast<std::uint32_t>(data.lineNumbers[n])),
                                data.lineNumbers[n + 1], 0});
      }
      for (const auto& rec : callee_line_records) {
        std::uint32_t pos = 0;
        if (rec.node >= 0) {
          pos = node_offset[static_cast<std::size_t>(rec.node)];
        } else {
          const int target_node = label_node[static_cast<std::size_t>(rec.label)];
          if (target_node < 0)
            continue;
          pos = node_offset[static_cast<std::size_t>(target_node)];
        }
        line_entries.push_back({pos, rec.line, 1});
      }
      std::stable_sort(line_entries.begin(), line_entries.end(),
                       [](const LineEntry& a, const LineEntry& b) {
                         if (a.pos != b.pos)
                           return a.pos < b.pos;
                         return a.priority < b.priority;
                       });
      std::vector<LineEntry> deduped;
      deduped.reserve(line_entries.size());
      for (const auto& e : line_entries) {
        if (!deduped.empty() && deduped.back().pos == e.pos)
          deduped.back() = e;
        else
          deduped.push_back(e);
      }
      std::vector<int> new_lines;
      new_lines.reserve(deduped.size() * 2);
      for (const auto& e : deduped) {
        new_lines.push_back(static_cast<int>(e.pos));
        new_lines.push_back(e.line);
      }

      std::vector<AngelScript::asSObjectVariableInfo> new_obj_info;
      new_obj_info.reserve(data.objVariableInfo.GetLength());
      for (asUINT n = 0; n < data.objVariableInfo.GetLength(); ++n) {
        auto info = data.objVariableInfo[n];
        info.programPos = map_caller_pos(info.programPos);
        new_obj_info.push_back(info);
      }
      std::stable_sort(new_obj_info.begin(), new_obj_info.end(),
                       [](const auto& a, const auto& b) { return a.programPos < b.programPos; });

      // Commit the new code and metadata.
      data.byteCode.SetLength(new_len);
      std::memcpy(data.byteCode.AddressOf(), new_code.data(), new_len * sizeof(asDWORD));
      data.variableSpace = static_cast<asDWORD>(new_vs);
      data.stackNeeded = new_vs + final_depths.max_depth;
      data.lineNumbers.SetLength(static_cast<asUINT>(new_lines.size()));
      for (std::size_t n = 0; n < new_lines.size(); ++n)
        data.lineNumbers[static_cast<asUINT>(n)] = new_lines[n];
      data.objVariableInfo.SetLength(static_cast<asUINT>(new_obj_info.size()));
      for (std::size_t n = 0; n < new_obj_info.size(); ++n)
        data.objVariableInfo[static_cast<asUINT>(n)] = new_obj_info[n];

      // Register the mapped callee local/temporary variables and their fresh slots.
      for (const auto& plan : plans) {
        if (plan.callee->scriptData == nullptr)
          continue;
        const auto& vars = plan.callee->scriptData->variables;
        for (asUINT n = 0; n < vars.GetLength(); ++n) {
          const auto* var = vars[n];
          const int new_offset = var->stackOffset + plan.shift;
          if (new_offset < 1 || new_offset > new_vs)
            continue;
          if (var->type.IsObject() || var->type.IsFuncdef() || var->type.IsReference())
            continue;
          if (auto* type_info = var->type.GetTypeInfo()) {
            type_info->AddRefInternal();
            if (auto* group = engine->FindConfigGroupForTypeInfo(type_info))
              group->AddRef();
          }
          func->AddVariable(var->name, var->type, new_offset, false);
        }
      }
      return true;
    }

    [[nodiscard]] bool WritesVar0(const BcInstr& ins) {
      const auto type = AngelScript::asBCInfo[static_cast<std::uint32_t>(ins.op)].type;
      switch (type) {
      case AngelScript::asBCTYPE_wW_ARG:
      case AngelScript::asBCTYPE_wW_rW_ARG:
      case AngelScript::asBCTYPE_wW_rW_rW_ARG:
      case AngelScript::asBCTYPE_wW_DW_ARG:
      case AngelScript::asBCTYPE_wW_QW_ARG:
      case AngelScript::asBCTYPE_wW_rW_DW_ARG:
      case AngelScript::asBCTYPE_wW_W_ARG:
        return true;
      default:
        break;
      }
      switch (ins.op) {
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
        return true;
      default:
        return false;
      }
    }

    [[nodiscard]] bool InstructionWritesVar(const BcInstr& ins, int var) {
      if (var < -32768 || var > 32767)
        return false;
      return WritesVar0(ins) && VarWord0(ins) == var;
    }

    struct UnrollCandidate {
      std::uint32_t body_start = 0;
      std::uint32_t cond_start = 0;
      std::uint32_t compare_index = 0;
      std::uint32_t branch_index = 0;
      std::uint32_t preheader_index = 0;
      std::uint32_t body_end = 0;
      int induction_var = 0;
      bool constant_bound = false;
      int bound_var = 0;
      std::int32_t bound_imm = 0;
    };

    [[nodiscard]] bool FindUnrollCandidate(const Decoded& decoded, UnrollCandidate& out) {
      const auto n = decoded.instrs.size();
      for (std::uint32_t bidx = 0; bidx < n; ++bidx) {
        const auto& branch = decoded.instrs[bidx];
        if (branch.op != AngelScript::asBC_JS)
          continue;
        std::uint32_t target_offset = 0;
        if (!BranchTargetOffset(branch, target_offset))
          continue;
        const auto target_it = decoded.offset_to_index.find(target_offset);
        if (target_it == decoded.offset_to_index.end())
          continue;
        const std::uint32_t body_start = target_it->second;
        if (body_start >= bidx || bidx == 0)
          continue;
        const std::uint32_t compare_index = bidx - 1;
        const auto& compare = decoded.instrs[compare_index];
        if (compare.op != AngelScript::asBC_CMPi && compare.op != AngelScript::asBC_CMPIi)
          continue;

        int induction = 0;
        bool constant_bound = false;
        int bound_var = 0;
        std::int32_t bound_imm = 0;
        if (compare.op == AngelScript::asBC_CMPi) {
          induction = VarWord0(compare);
          bound_var = VarWord1(compare);
          if (induction == bound_var)
            continue;
          constant_bound = false;
        } else {
          induction = VarWord0(compare);
          bound_imm = static_cast<std::int32_t>(compare.w[1]);
          constant_bound = true;
        }

        std::uint32_t cond_start = compare_index;
        while (cond_start > 0) {
          const auto prev = decoded.instrs[cond_start - 1].op;
          if (prev != AngelScript::asBC_SUSPEND && prev != AngelScript::asBC_JitEntry)
            break;
          --cond_start;
        }
        if (cond_start <= body_start || cond_start >= compare_index)
          continue;

        int inc_count = 0;
        bool body_unsafe = false;
        std::uint32_t body_words = 0;
        for (std::uint32_t i = body_start; i < cond_start; ++i) {
          const auto& ins = decoded.instrs[i];
          if (IsBranch(ins.op) || ins.op == AngelScript::asBC_JMPP || ins.op == AngelScript::asBC_RET ||
              ins.op == AngelScript::asBC_TryBlock || ins.op == AngelScript::asBC_VAR ||
              ins.op == AngelScript::asBC_GETOBJ || ins.op == AngelScript::asBC_GETOBJREF ||
              ins.op == AngelScript::asBC_GETREF || ins.op == AngelScript::asBC_ALLOC ||
              ins.op == AngelScript::asBC_CallPtr || ins.op == AngelScript::asBC_CALLINTF ||
              ins.op == AngelScript::asBC_CALLBND || ins.op == AngelScript::asBC_Thiscall1) {
            body_unsafe = true;
            break;
          }
          body_words += ins.size;
          if (ins.op == AngelScript::asBC_IncVi && VarWord0(ins) == induction) {
            ++inc_count;
            continue;
          }
          if (InstructionWritesVar(ins, induction)) {
            body_unsafe = true;
            break;
          }
          if (!constant_bound && InstructionWritesVar(ins, bound_var)) {
            body_unsafe = true;
            break;
          }
          if ((ins.op == AngelScript::asBC_PSF || ins.op == AngelScript::asBC_LDV) &&
              (VarWord0(ins) == induction || (!constant_bound && VarWord0(ins) == bound_var))) {
            body_unsafe = true;
            break;
          }
        }
        if (body_unsafe || inc_count != 1 || body_words == 0 || body_words > 512)
          continue;

        const std::uint32_t body_offset = decoded.instrs[body_start].offset;
        const std::uint32_t cond_offset = decoded.instrs[cond_start].offset;
        const std::uint32_t cond_end_offset = decoded.instrs[bidx].offset + decoded.instrs[bidx].size;
        bool preheader_found = false;
        std::uint32_t preheader_index = 0;
        bool structure_ok = true;
        for (std::uint32_t i = 0; i < n; ++i) {
          const auto& ins = decoded.instrs[i];
          if (!IsBranch(ins.op))
            continue;
          std::uint32_t target = 0;
          if (!BranchTargetOffset(ins, target))
            continue;
          if (i == bidx) {
            if (target != body_offset)
              structure_ok = false;
            continue;
          }
          if (target == cond_offset) {
            if (preheader_found || ins.op != AngelScript::asBC_JMP || i >= body_start) {
              structure_ok = false;
              break;
            }
            preheader_found = true;
            preheader_index = i;
          } else if (target >= body_offset && target < cond_end_offset) {
            structure_ok = false;
            break;
          }
        }
        if (!structure_ok || !preheader_found)
          continue;

        out.body_start = body_start;
        out.cond_start = cond_start;
        out.compare_index = compare_index;
        out.branch_index = bidx;
        out.preheader_index = preheader_index;
        out.body_end = cond_start;
        out.induction_var = induction;
        out.constant_bound = constant_bound;
        out.bound_var = bound_var;
        out.bound_imm = bound_imm;
        return true;
      }
      return false;
    }

    constexpr int kUnrollFactor = 4;

    [[nodiscard]] bool UnrollPass(AngelScript::asCScriptFunction* func, AngelScript::asCScriptEngine* engine) {
      auto& data = *func->scriptData;
      if (data.tryCatchInfo.GetLength() != 0 || data.sectionIdxs.GetLength() != 0)
        return false;
      if (data.byteCode.GetLength() == 0)
        return false;
      for (asUINT i = 0; i < data.variables.GetLength(); ++i) {
        const auto* var = data.variables[i];
        if (var->onHeap || var->type.IsObject() || var->type.IsFuncdef())
          return false;
      }

      const auto old_len = static_cast<std::uint32_t>(data.byteCode.GetLength());
      const asDWORD* old_raw = data.byteCode.AddressOf();
      Decoded decoded;
      if (!Decode(old_raw, old_len, decoded))
        return false;
      UnrollCandidate cand;
      if (!FindUnrollCandidate(decoded, cand))
        return false;

      const int old_vs = static_cast<int>(data.variableSpace);
      const bool variable_guard = !cand.constant_bound;
      const int temp_i = old_vs + 2;
      const int temp_bound = old_vs + 4;
      const int temp_const = old_vs + 6;
      const int new_vs = variable_guard ? old_vs + 6 : old_vs;
      if (new_vs > 32760)
        return false;

      std::int32_t guard_imm = 0;
      if (!variable_guard) {
        const std::int64_t limit = static_cast<std::int64_t>(cand.bound_imm) - (kUnrollFactor - 1);
        if (limit < INT32_MIN || limit > INT32_MAX)
          return false;
        guard_imm = static_cast<std::int32_t>(limit);
      }

      std::vector<int> labels(decoded.instrs.size(), -1);
      std::vector<int> label_node;
      int label_count = static_cast<int>(decoded.instrs.size());
      for (int i = 0; i < label_count; ++i)
        labels[i] = i;
      label_node.assign(static_cast<std::size_t>(label_count), -1);
      const auto alloc_label = [&]() -> int {
        label_node.push_back(-1);
        return static_cast<int>(label_node.size()) - 1;
      };
      const int header_label = alloc_label();
      const int unrolled_body_label = alloc_label();
      const int cmp_label = labels[cand.compare_index];

      std::vector<OutNode> out;
      out.reserve(decoded.instrs.size() + 2 * (cand.body_end - cand.body_start) * kUnrollFactor + 32);
      struct CopyRange {
        int first_node = -1;
        std::uint32_t old_start = 0;
        std::uint32_t old_end = 0;
      };
      std::vector<CopyRange> copy_ranges;

      const auto emit = [&](const BcInstr& ins, int branch_label = -1) {
        OutNode node;
        node.ins = ins;
        node.branch_label = branch_label;
        out.push_back(node);
        return static_cast<int>(out.size()) - 1;
      };
      const auto zero_jit_entry = [](BcInstr& ins) {
        if (ins.op == AngelScript::asBC_JitEntry) {
          ins.w[1] = 0;
          ins.w[2] = 0;
        }
      };

      const auto make_var0_var1 = [](AngelScript::asEBCInstr op, int var0, int var1) {
        BcInstr ins;
        ins.op = op;
        ins.size = 2;
        ins.w[0] = static_cast<asDWORD>(op) |
                   (static_cast<asDWORD>(static_cast<std::uint16_t>(var0)) << 16);
        ins.w[1] = static_cast<asDWORD>(static_cast<std::uint16_t>(var1));
        return ins;
      };
      const auto make_var0_var1_var2 = [](AngelScript::asEBCInstr op, int var0, int var1, int var2) {
        BcInstr ins;
        ins.op = op;
        ins.size = 2;
        ins.w[0] = static_cast<asDWORD>(op) |
                   (static_cast<asDWORD>(static_cast<std::uint16_t>(var0)) << 16);
        ins.w[1] = static_cast<asDWORD>(static_cast<std::uint16_t>(var1)) |
                   (static_cast<asDWORD>(static_cast<std::uint16_t>(var2)) << 16);
        return ins;
      };

      for (std::uint32_t i = 0; i < decoded.instrs.size(); ++i) {
        label_node[static_cast<std::size_t>(labels[i])] = static_cast<int>(out.size());
        if (variable_guard && i == cand.preheader_index) {
          emit(make_var0_var1(AngelScript::asBC_iTOi64, temp_bound, cand.bound_var));
          BcInstr init_const;
          init_const.op = AngelScript::asBC_SetV8;
          init_const.size = 3;
          init_const.w[0] = static_cast<asDWORD>(AngelScript::asBC_SetV8) |
                            (static_cast<asDWORD>(static_cast<std::uint16_t>(temp_const)) << 16);
          const std::uint64_t const_bits = static_cast<std::uint64_t>(kUnrollFactor - 1);
          init_const.w[1] = static_cast<asDWORD>(const_bits & 0xFFFFFFFFull);
          init_const.w[2] = static_cast<asDWORD>(const_bits >> 32);
          emit(init_const);
          emit(make_var0_var1_var2(AngelScript::asBC_SUBi64, temp_bound, temp_bound, temp_const));
        }
        BcInstr copy = decoded.instrs[i];
        int branch_label = -1;
        if (IsBranch(copy.op)) {
          std::uint32_t target = 0;
          if (!BranchTargetOffset(copy, target))
            return false;
          const auto it = decoded.offset_to_index.find(target);
          if (it == decoded.offset_to_index.end())
            return false;
          branch_label = labels[it->second];
          if (i == cand.preheader_index)
            branch_label = header_label;
          copy.w[1] = 0;
        } else {
          zero_jit_entry(copy);
        }
        emit(copy, branch_label);
      }

      const auto make_jmp = [](int label) {
        BcInstr ins;
        ins.op = AngelScript::asBC_JMP;
        ins.size = 2;
        ins.w[0] = static_cast<asDWORD>(AngelScript::asBC_JMP);
        ins.w[1] = 0;
        (void)label;
        return ins;
      };
      const auto make_branch = [](AngelScript::asEBCInstr op) {
        BcInstr ins;
        ins.op = op;
        ins.size = 2;
        ins.w[0] = static_cast<asDWORD>(op);
        ins.w[1] = 0;
        return ins;
      };

      auto emit_range_copy = [&](std::uint32_t start_idx, std::uint32_t end_idx, std::uint32_t old_start_off,
                                 std::uint32_t old_end_off) {
        CopyRange range;
        range.first_node = static_cast<int>(out.size());
        range.old_start = old_start_off;
        range.old_end = old_end_off;
        for (std::uint32_t i = start_idx; i < end_idx; ++i) {
          BcInstr copy = decoded.instrs[i];
          zero_jit_entry(copy);
          emit(copy);
        }
        copy_ranges.push_back(range);
      };

      const std::uint32_t cond_start_off = decoded.instrs[cand.cond_start].offset;
      const std::uint32_t cond_prefix_end_off = decoded.instrs[cand.compare_index].offset;
      const std::uint32_t body_start_off = decoded.instrs[cand.body_start].offset;
      const std::uint32_t body_end_off = decoded.instrs[cand.body_end].offset;

      label_node[static_cast<std::size_t>(header_label)] = static_cast<int>(out.size());
      emit_range_copy(cand.cond_start, cand.compare_index, cond_start_off, cond_prefix_end_off);
      if (variable_guard) {
        emit(make_var0_var1(AngelScript::asBC_iTOi64, temp_i, cand.induction_var));
        emit(make_var0_var1(AngelScript::asBC_CMPi64, temp_i, temp_bound));
      } else {
        BcInstr cmp;
        cmp.op = AngelScript::asBC_CMPIi;
        cmp.size = 2;
        cmp.w[0] = static_cast<asDWORD>(AngelScript::asBC_CMPIi) |
                   (static_cast<asDWORD>(static_cast<std::uint16_t>(cand.induction_var)) << 16);
        cmp.w[1] = static_cast<asDWORD>(guard_imm);
        emit(cmp);
      }
      emit(make_branch(AngelScript::asBC_JS), unrolled_body_label);
      emit(make_jmp(cmp_label), cmp_label);

      label_node[static_cast<std::size_t>(unrolled_body_label)] = static_cast<int>(out.size());
      for (int k = 0; k < kUnrollFactor; ++k) {
        emit_range_copy(cand.body_start, cand.body_end, body_start_off, body_end_off);
        if (k + 1 < kUnrollFactor)
          emit_range_copy(cand.cond_start, cand.compare_index, cond_start_off, cond_prefix_end_off);
      }
      emit(make_jmp(header_label), header_label);

      std::vector<std::uint32_t> node_offset(out.size() + 1, 0);
      for (std::size_t i = 0; i < out.size(); ++i)
        node_offset[i + 1] = node_offset[i] + out[i].ins.size;
      const std::uint32_t new_len = node_offset.back();
      for (std::size_t i = 0; i < out.size(); ++i) {
        auto& node = out[i];
        if (node.branch_label < 0)
          continue;
        const int target_node = label_node[static_cast<std::size_t>(node.branch_label)];
        if (target_node < 0)
          return false;
        const std::int64_t disp = static_cast<std::int64_t>(node_offset[static_cast<std::size_t>(target_node)]) -
                                  static_cast<std::int64_t>(node_offset[i] + node.ins.size);
        node.ins.w[1] = static_cast<asDWORD>(static_cast<std::int32_t>(disp));
      }
      std::vector<asDWORD> new_code(new_len);
      for (std::size_t i = 0; i < out.size(); ++i)
        std::memcpy(&new_code[node_offset[i]], out[i].ins.w.data(), out[i].ins.size * sizeof(asDWORD));

      Decoded check;
      if (!Decode(new_code.data(), new_len, check))
        return false;
      DepthInfo final_depths;
      if (!SimulateDepths(check, engine, final_depths))
        return false;

      std::vector<std::uint32_t> old_to_new(decoded.instrs.size(), 0);
      for (std::size_t i = 0; i < decoded.instrs.size(); ++i) {
        const int target_node = label_node[static_cast<std::size_t>(labels[i])];
        if (target_node < 0)
          return false;
        old_to_new[i] = node_offset[static_cast<std::size_t>(target_node)];
      }
      const auto map_pos = [&](std::uint32_t pos) -> std::uint32_t {
        const auto it = decoded.offset_to_index.find(pos);
        if (it != decoded.offset_to_index.end())
          return old_to_new[it->second];
        for (const auto& ins : decoded.instrs) {
          if (ins.offset >= pos)
            return old_to_new[decoded.offset_to_index.at(ins.offset)];
        }
        return new_len;
      };

      std::vector<int> new_lines;
      struct LineEntry {
        std::uint32_t pos;
        int line;
      };
      std::vector<LineEntry> line_entries;
      for (asUINT n = 0; n + 1 < data.lineNumbers.GetLength(); n += 2)
        line_entries.push_back({map_pos(static_cast<std::uint32_t>(data.lineNumbers[n])), data.lineNumbers[n + 1]});
      for (const auto& range : copy_ranges) {
        const std::uint32_t new_start = node_offset[static_cast<std::size_t>(range.first_node)];
        for (asUINT n = 0; n + 1 < data.lineNumbers.GetLength(); n += 2) {
          const auto pos = static_cast<std::uint32_t>(data.lineNumbers[n]);
          if (pos >= range.old_start && pos < range.old_end)
            line_entries.push_back({new_start + (pos - range.old_start), data.lineNumbers[n + 1]});
        }
      }
      std::stable_sort(line_entries.begin(), line_entries.end(),
                       [](const LineEntry& a, const LineEntry& b) { return a.pos < b.pos; });
      std::vector<LineEntry> deduped;
      for (const auto& e : line_entries) {
        if (!deduped.empty() && deduped.back().pos == e.pos)
          deduped.back() = e;
        else
          deduped.push_back(e);
      }
      new_lines.reserve(deduped.size() * 2);
      for (const auto& e : deduped) {
        new_lines.push_back(static_cast<int>(e.pos));
        new_lines.push_back(e.line);
      }

      std::vector<AngelScript::asSObjectVariableInfo> new_obj_info;
      for (asUINT n = 0; n < data.objVariableInfo.GetLength(); ++n) {
        auto info = data.objVariableInfo[n];
        info.programPos = map_pos(info.programPos);
        new_obj_info.push_back(info);
      }
      for (const auto& range : copy_ranges) {
        const std::uint32_t new_start = node_offset[static_cast<std::size_t>(range.first_node)];
        for (asUINT n = 0; n < data.objVariableInfo.GetLength(); ++n) {
          const auto info = data.objVariableInfo[n];
          if (info.programPos >= range.old_start && info.programPos < range.old_end) {
            auto copy = info;
            copy.programPos = new_start + (info.programPos - range.old_start);
            new_obj_info.push_back(copy);
          }
        }
      }
      std::stable_sort(new_obj_info.begin(), new_obj_info.end(),
                       [](const auto& a, const auto& b) { return a.programPos < b.programPos; });

      data.byteCode.SetLength(new_len);
      std::memcpy(data.byteCode.AddressOf(), new_code.data(), new_len * sizeof(asDWORD));
      data.variableSpace = static_cast<asDWORD>(new_vs);
      data.stackNeeded = new_vs + final_depths.max_depth;
      data.lineNumbers.SetLength(static_cast<asUINT>(new_lines.size()));
      for (std::size_t i = 0; i < new_lines.size(); ++i)
        data.lineNumbers[static_cast<asUINT>(i)] = new_lines[i];
      data.objVariableInfo.SetLength(static_cast<asUINT>(new_obj_info.size()));
      for (std::size_t i = 0; i < new_obj_info.size(); ++i)
        data.objVariableInfo[static_cast<asUINT>(i)] = new_obj_info[i];
      return true;
    }

    [[nodiscard]] asEBCInstr InvertLoopBranch(asEBCInstr op) {
      switch (op) {
      case AngelScript::asBC_JS:
        return AngelScript::asBC_JNS;
      case AngelScript::asBC_JNS:
        return AngelScript::asBC_JS;
      case AngelScript::asBC_JZ:
        return AngelScript::asBC_JNZ;
      case AngelScript::asBC_JNZ:
        return AngelScript::asBC_JZ;
      case AngelScript::asBC_JP:
        return AngelScript::asBC_JNP;
      case AngelScript::asBC_JNP:
        return AngelScript::asBC_JP;
      case AngelScript::asBC_JLowZ:
        return AngelScript::asBC_JLowNZ;
      case AngelScript::asBC_JLowNZ:
        return AngelScript::asBC_JLowZ;
      default:
        return AngelScript::asBC_MAXBYTECODE;
      }
    }

    // Unrolling for loop shapes the canonical counted-loop pass skips: loops with internal forward
    // branches (continue/break) and unconditional-back-edge loops (while(true)). Each copy keeps the
    // loop condition and all SUSPEND/JitEntry points; intermediate conditional exits are inverted so
    // the hot path falls through into the next copy and one back-edge remains per batch.
    [[nodiscard]] bool BlockUnrollPass(AngelScript::asCScriptFunction* func, AngelScript::asCScriptEngine* engine) {
      auto& data = *func->scriptData;
      if (data.tryCatchInfo.GetLength() != 0 || data.sectionIdxs.GetLength() != 0)
        return false;
      if (data.byteCode.GetLength() == 0)
        return false;
      const auto old_len = static_cast<std::uint32_t>(data.byteCode.GetLength());
      const asDWORD* old_raw = data.byteCode.AddressOf();
      Decoded decoded;
      if (!Decode(old_raw, old_len, decoded))
        return false;
      const auto n = static_cast<std::uint32_t>(decoded.instrs.size());
      if (n < 2)
        return false;

      struct GeneralLoop {
        std::uint32_t header = 0;
        std::uint32_t tail = 0;
        bool unconditional = false;
      };

      const auto validate_loop = [&](const GeneralLoop& loop) -> bool {
        if (loop.header >= loop.tail || loop.tail >= n)
          return false;
        const auto& tail_ins = decoded.instrs[loop.tail];
        if (loop.unconditional) {
          if (tail_ins.op != AngelScript::asBC_JMP)
            return false;
        } else if (InvertLoopBranch(tail_ins.op) == AngelScript::asBC_MAXBYTECODE ||
                   loop.tail + 1 >= n) {
          return false;
        }
        std::uint32_t words = 0;
        for (std::uint32_t i = loop.header; i <= loop.tail; ++i) {
          const auto& ins = decoded.instrs[i];
          if (ins.op == AngelScript::asBC_TryBlock || ins.op == AngelScript::asBC_VarDecl)
            return false;
          words += ins.size;
        }
        if (words == 0 || words > 1024)
          return false;
        bool has_exit = false;
        for (std::uint32_t k = 0; k < n; ++k) {
          const auto& ins = decoded.instrs[k];
          if (!IsBranch(ins.op))
            continue;
          std::uint32_t target_offset = 0;
          if (!BranchTargetOffset(ins, target_offset))
            return false;
          const auto it = decoded.offset_to_index.find(target_offset);
          if (it == decoded.offset_to_index.end())
            return false;
          const auto ti = it->second;
          const bool inside = k >= loop.header && k <= loop.tail;
          if (!inside) {
            if (ti > loop.header && ti <= loop.tail)
              return false;
            continue;
          }
          if (k == loop.tail) {
            if (ti != loop.header)
              return false;
            continue;
          }
          if (ti < loop.header || ti > loop.tail) {
            has_exit = true;
            continue;
          }
          if (ti == loop.header || ti == k)
            return false;
        }
        if (loop.unconditional && !has_exit)
          return false;
        return true;
      };

      std::vector<GeneralLoop> candidates;
      for (std::uint32_t i = 0; i < n; ++i) {
        const auto& ins = decoded.instrs[i];
        if (!IsBranch(ins.op))
          continue;
        std::uint32_t target_offset = 0;
        if (!BranchTargetOffset(ins, target_offset))
          continue;
        const auto it = decoded.offset_to_index.find(target_offset);
        if (it == decoded.offset_to_index.end() || it->second >= i)
          continue;
        GeneralLoop loop;
        loop.header = it->second;
        loop.tail = i;
        if (ins.op == AngelScript::asBC_JMP) {
          loop.unconditional = true;
        } else if (InvertLoopBranch(ins.op) == AngelScript::asBC_MAXBYTECODE) {
          continue;
        }
        if (validate_loop(loop))
          candidates.push_back(loop);
      }
      if (candidates.empty())
        return false;
      std::sort(candidates.begin(), candidates.end(), [](const GeneralLoop& a, const GeneralLoop& b) {
        const auto sa = a.tail - a.header;
        const auto sb = b.tail - b.header;
        if (sa != sb)
          return sa < sb;
        return a.header < b.header;
      });
      std::vector<GeneralLoop> selected;
      for (const auto& loop : candidates) {
        bool overlap = false;
        for (const auto& s : selected) {
          if (!(loop.tail < s.header || loop.header > s.tail)) {
            overlap = true;
            break;
          }
        }
        if (!overlap)
          selected.push_back(loop);
      }
      std::sort(selected.begin(), selected.end(),
                [](const GeneralLoop& a, const GeneralLoop& b) { return a.header < b.header; });

      struct LoopInfo {
        GeneralLoop loop;
        std::vector<std::vector<int>> copy_labels;
        std::vector<std::vector<int>> copy_nodes;
        std::vector<int> copy_end_nodes;
      };
      std::vector<LoopInfo> infos(selected.size());
      std::vector<int> label_node;
      const auto alloc_label = [&]() -> int {
        label_node.push_back(-1);
        return static_cast<int>(label_node.size()) - 1;
      };
      std::vector<int> orig_label(n);
      for (auto& l : orig_label)
        l = alloc_label();
      constexpr int kCopies = 4;
      for (std::size_t li = 0; li < selected.size(); ++li) {
        auto& info = infos[li];
        info.loop = selected[li];
        const auto len = info.loop.tail - info.loop.header + 1;
        info.copy_labels.assign(kCopies, std::vector<int>(len));
        info.copy_nodes.assign(kCopies, std::vector<int>(len, -1));
        info.copy_end_nodes.assign(kCopies, -1);
        for (int k = 0; k < kCopies; ++k) {
          for (std::uint32_t j = 0; j < len; ++j)
            info.copy_labels[static_cast<std::size_t>(k)][j] = alloc_label();
        }
      }

      std::vector<OutNode> out;
      out.reserve(n * 2 + 32);
      const auto emit = [&](const BcInstr& ins, int branch_label = -1) {
        OutNode node;
        node.ins = ins;
        node.branch_label = branch_label;
        out.push_back(node);
        return static_cast<int>(out.size()) - 1;
      };
      std::vector<int> base_node(n, -1);
      const auto find_loop = [&](std::uint32_t idx) -> int {
        for (std::size_t li = 0; li < selected.size(); ++li) {
          if (idx >= selected[li].header && idx <= selected[li].tail)
            return static_cast<int>(li);
        }
        return -1;
      };
      std::size_t sel_index = 0;
      for (std::uint32_t i = 0; i < n;) {
        if (sel_index < selected.size() && selected[sel_index].header == i) {
          auto& info = infos[sel_index];
          const auto& loop = info.loop;
          const auto len = loop.tail - loop.header + 1;
          for (int k = 0; k < kCopies; ++k) {
            for (std::uint32_t j = 0; j < len; ++j) {
              const std::uint32_t old_idx = loop.header + j;
              const int local = static_cast<int>(j);
              label_node[static_cast<std::size_t>(info.copy_labels[static_cast<std::size_t>(k)][j])] =
                  static_cast<int>(out.size());
              BcInstr copy = decoded.instrs[old_idx];
              int branch_label = -1;
              if (old_idx == loop.tail) {
                if (loop.unconditional) {
                  if (k + 1 < kCopies) {
                    info.copy_nodes[static_cast<std::size_t>(k)][j] = -1;
                    continue;
                  }
                  copy.w[1] = 0;
                  branch_label = info.copy_labels[0][0];
                } else if (k + 1 < kCopies) {
                  const auto inverse = InvertLoopBranch(copy.op);
                  copy.op = inverse;
                  copy.w[0] = (copy.w[0] & 0xFFFFFF00u) | static_cast<asDWORD>(inverse);
                  copy.w[1] = 0;
                  branch_label = orig_label[loop.tail + 1];
                } else {
                  copy.w[1] = 0;
                  branch_label = info.copy_labels[0][0];
                }
              } else if (IsBranch(copy.op)) {
                std::uint32_t target_offset = 0;
                if (!BranchTargetOffset(copy, target_offset))
                  return false;
                const auto it = decoded.offset_to_index.find(target_offset);
                if (it == decoded.offset_to_index.end())
                  return false;
                const auto ti = it->second;
                if (ti >= loop.header && ti <= loop.tail) {
                  branch_label = info.copy_labels[static_cast<std::size_t>(k)][ti - loop.header];
                } else {
                  branch_label = orig_label[ti];
                }
                copy.w[1] = 0;
              } else if (copy.op == AngelScript::asBC_JitEntry) {
                copy.w[1] = 0;
                copy.w[2] = 0;
              }
              const int node = emit(copy, branch_label);
              info.copy_nodes[static_cast<std::size_t>(k)][j] = node;
              (void)local;
            }
            info.copy_end_nodes[static_cast<std::size_t>(k)] = static_cast<int>(out.size());
          }
          for (std::uint32_t j = 0; j < len; ++j) {
            const auto old_idx = loop.header + j;
            int node = info.copy_nodes[0][j];
            if (node < 0) {
              for (int k = kCopies - 1; k >= 0 && node < 0; --k)
                node = info.copy_nodes[static_cast<std::size_t>(k)][j];
            }
            base_node[old_idx] = node;
            label_node[static_cast<std::size_t>(orig_label[old_idx])] =
                node >= 0 ? node : info.copy_end_nodes[0];
          }
          i = loop.tail + 1;
          ++sel_index;
          continue;
        }
        label_node[static_cast<std::size_t>(orig_label[i])] = static_cast<int>(out.size());
        BcInstr copy = decoded.instrs[i];
        int branch_label = -1;
        if (IsBranch(copy.op)) {
          std::uint32_t target_offset = 0;
          if (!BranchTargetOffset(copy, target_offset))
            return false;
          const auto it = decoded.offset_to_index.find(target_offset);
          if (it == decoded.offset_to_index.end())
            return false;
          const auto ti = it->second;
          const int li = find_loop(ti);
          if (li >= 0) {
            if (ti != selected[static_cast<std::size_t>(li)].header)
              return false;
            branch_label = orig_label[ti];
          } else {
            branch_label = orig_label[ti];
          }
          copy.w[1] = 0;
        } else if (copy.op == AngelScript::asBC_JitEntry) {
          copy.w[1] = 0;
          copy.w[2] = 0;
        }
        const int node = emit(copy, branch_label);
        base_node[i] = node;
        ++i;
      }

      std::vector<std::uint32_t> node_offset(out.size() + 1, 0);
      for (std::size_t i = 0; i < out.size(); ++i)
        node_offset[i + 1] = node_offset[i] + out[i].ins.size;
      const std::uint32_t new_len = node_offset.back();
      for (std::size_t i = 0; i < out.size(); ++i) {
        auto& node = out[i];
        if (node.branch_label < 0)
          continue;
        const int target_node = label_node[static_cast<std::size_t>(node.branch_label)];
        if (target_node < 0)
          return false;
        const std::int64_t disp = static_cast<std::int64_t>(node_offset[static_cast<std::size_t>(target_node)]) -
                                  static_cast<std::int64_t>(node_offset[i] + node.ins.size);
        node.ins.w[1] = static_cast<asDWORD>(static_cast<std::int32_t>(disp));
      }
      std::vector<asDWORD> new_code(new_len);
      for (std::size_t i = 0; i < out.size(); ++i)
        std::memcpy(&new_code[node_offset[i]], out[i].ins.w.data(), out[i].ins.size * sizeof(asDWORD));

      Decoded check;
      if (!Decode(new_code.data(), new_len, check))
        return false;
      DepthInfo final_depths;
      if (!SimulateDepths(check, engine, final_depths))
        return false;

      const auto find_old_index = [&](std::uint32_t pos) -> int {
        const auto exact = decoded.offset_to_index.find(pos);
        if (exact != decoded.offset_to_index.end())
          return static_cast<int>(exact->second);
        int lo = 0;
        int hi = static_cast<int>(decoded.instrs.size());
        while (lo + 1 < hi) {
          const int mid = lo + (hi - lo) / 2;
          if (decoded.instrs[static_cast<std::size_t>(mid)].offset <= pos)
            lo = mid;
          else
            hi = mid;
        }
        if (lo < static_cast<int>(decoded.instrs.size()) &&
            decoded.instrs[static_cast<std::size_t>(lo)].offset <= pos)
          return lo;
        return -1;
      };
      const auto map_base = [&](std::uint32_t pos) -> std::uint32_t {
        if (pos >= old_len)
          return new_len;
        const int idx = find_old_index(pos);
        if (idx < 0)
          return new_len;
        const int node = base_node[static_cast<std::size_t>(idx)];
        if (node < 0)
          return new_len;
        return node_offset[static_cast<std::size_t>(node)] +
               (pos - decoded.instrs[static_cast<std::size_t>(idx)].offset);
      };

      std::vector<int> new_lines;
      struct LineEntry {
        std::uint32_t pos;
        int line;
      };
      std::vector<LineEntry> line_entries;
      for (asUINT t = 0; t + 1 < data.lineNumbers.GetLength(); t += 2)
        line_entries.push_back({map_base(static_cast<std::uint32_t>(data.lineNumbers[t])), data.lineNumbers[t + 1]});
      for (std::size_t li = 0; li < infos.size(); ++li) {
        const auto& info = infos[li];
        const auto& loop = info.loop;
        const auto len = loop.tail - loop.header + 1;
        const std::uint32_t old_start = decoded.instrs[loop.header].offset;
        const std::uint32_t old_end = decoded.instrs[loop.tail].offset + decoded.instrs[loop.tail].size;
        for (asUINT t = 0; t + 1 < data.lineNumbers.GetLength(); t += 2) {
          const auto pos = static_cast<std::uint32_t>(data.lineNumbers[t]);
          if (pos < old_start || pos >= old_end)
            continue;
          const int idx = find_old_index(pos);
          if (idx < static_cast<int>(loop.header) || idx > static_cast<int>(loop.tail))
            continue;
          const auto local = static_cast<std::uint32_t>(idx) - loop.header;
          for (int k = 0; k < kCopies; ++k) {
            int node = info.copy_nodes[static_cast<std::size_t>(k)][local];
            if (node < 0) {
              for (std::uint32_t j = local + 1; j < len && node < 0; ++j)
                node = info.copy_nodes[static_cast<std::size_t>(k)][j];
            }
            const std::uint32_t node_pos =
                node >= 0 ? node_offset[static_cast<std::size_t>(node)]
                          : node_offset[static_cast<std::size_t>(info.copy_end_nodes[static_cast<std::size_t>(k)])];
            line_entries.push_back(
                {node_pos + (node >= 0 ? pos - decoded.instrs[static_cast<std::size_t>(idx)].offset : 0),
                 data.lineNumbers[t + 1]});
          }
        }
      }
      std::stable_sort(line_entries.begin(), line_entries.end(),
                       [](const LineEntry& a, const LineEntry& b) { return a.pos < b.pos; });
      std::vector<LineEntry> deduped;
      deduped.reserve(line_entries.size());
      for (const auto& e : line_entries) {
        if (!deduped.empty() && deduped.back().pos == e.pos)
          deduped.back().line = e.line;
        else
          deduped.push_back(e);
      }
      new_lines.reserve(deduped.size() * 2);
      for (const auto& e : deduped) {
        new_lines.push_back(static_cast<int>(e.pos));
        new_lines.push_back(e.line);
      }

      std::vector<AngelScript::asSObjectVariableInfo> new_obj_info;
      for (asUINT t = 0; t < data.objVariableInfo.GetLength(); ++t) {
        auto info = data.objVariableInfo[t];
        info.programPos = map_base(info.programPos);
        new_obj_info.push_back(info);
      }
      for (std::size_t li = 0; li < infos.size(); ++li) {
        const auto& info = infos[li];
        const auto& loop = info.loop;
        const auto len = loop.tail - loop.header + 1;
        const std::uint32_t old_start = decoded.instrs[loop.header].offset;
        const std::uint32_t old_end = decoded.instrs[loop.tail].offset + decoded.instrs[loop.tail].size;
        for (asUINT t = 0; t < data.objVariableInfo.GetLength(); ++t) {
          const auto& orig = data.objVariableInfo[t];
          const auto pos = static_cast<std::uint32_t>(orig.programPos);
          if (pos < old_start || pos >= old_end)
            continue;
          const int idx = find_old_index(pos);
          if (idx < static_cast<int>(loop.header) || idx > static_cast<int>(loop.tail))
            continue;
          const auto local = static_cast<std::uint32_t>(idx) - loop.header;
          for (int k = 0; k < kCopies; ++k) {
            int node = info.copy_nodes[static_cast<std::size_t>(k)][local];
            if (node < 0) {
              for (std::uint32_t j = local + 1; j < len && node < 0; ++j)
                node = info.copy_nodes[static_cast<std::size_t>(k)][j];
            }
            auto copy = orig;
            const std::uint32_t node_pos =
                node >= 0 ? node_offset[static_cast<std::size_t>(node)]
                          : node_offset[static_cast<std::size_t>(info.copy_end_nodes[static_cast<std::size_t>(k)])];
            copy.programPos = node_pos + (node >= 0 ? pos - decoded.instrs[static_cast<std::size_t>(idx)].offset : 0);
            new_obj_info.push_back(copy);
          }
        }
      }
      std::stable_sort(new_obj_info.begin(), new_obj_info.end(),
                       [](const auto& a, const auto& b) { return a.programPos < b.programPos; });

      data.byteCode.SetLength(new_len);
      std::memcpy(data.byteCode.AddressOf(), new_code.data(), new_len * sizeof(asDWORD));
      data.stackNeeded = static_cast<int>(data.variableSpace) + final_depths.max_depth;
      data.lineNumbers.SetLength(static_cast<asUINT>(new_lines.size()));
      for (std::size_t t = 0; t < new_lines.size(); ++t)
        data.lineNumbers[static_cast<asUINT>(t)] = new_lines[t];
      data.objVariableInfo.SetLength(static_cast<asUINT>(new_obj_info.size()));
      for (std::size_t t = 0; t < new_obj_info.size(); ++t)
        data.objVariableInfo[static_cast<asUINT>(t)] = new_obj_info[t];
      return true;
    }

  } // namespace

  namespace {
    struct CodeReferences {
      std::unordered_map<const AngelScript::asCObjectType*, std::int64_t> obj_types;
      std::unordered_map<int, std::int64_t> func_ids;
      std::unordered_map<int, std::int64_t> sys_groups;
      std::unordered_map<const AngelScript::asCScriptFunction*, std::int64_t> func_ptrs;
      std::unordered_map<AngelScript::asCGlobalProperty*, std::int64_t> prop_groups;
      std::unordered_set<AngelScript::asCGlobalProperty*> props;
      std::unordered_map<void*, std::int64_t> strings;
    };

    void ScanCodeReferences(AngelScript::asCScriptFunction* func, const asDWORD* bc, asUINT length,
                            CodeReferences& refs) {
      for (asUINT n = 0; n < length;) {
        const auto op = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const asBYTE*>(&bc[n]));
        if (static_cast<asUINT>(op) >= AngelScript::asBC_MAXBYTECODE)
          break;
        const auto size = AngelScript::asBCTypeSize[AngelScript::asBCInfo[static_cast<asUINT>(op)].type];
        if (size <= 0 || n + static_cast<asUINT>(size) > length)
          break;
        switch (op) {
        case AngelScript::asBC_OBJTYPE:
        case AngelScript::asBC_FREE:
        case AngelScript::asBC_REFCPY:
        case AngelScript::asBC_RefCpyV: {
          auto* obj_type = reinterpret_cast<AngelScript::asCObjectType*>(asBC_PTRARG(&bc[n]));
          if (obj_type != nullptr)
            ++refs.obj_types[obj_type];
          break;
        }
        case AngelScript::asBC_ALLOC: {
          auto* obj_type = reinterpret_cast<AngelScript::asCObjectType*>(asBC_PTRARG(&bc[n]));
          if (obj_type != nullptr)
            ++refs.obj_types[obj_type];
          const int func_id = asBC_INTARG(&bc[n] + AS_PTR_SIZE);
          if (func_id > 0)
            ++refs.func_ids[func_id];
          break;
        }
        case AngelScript::asBC_PGA:
        case AngelScript::asBC_PshGPtr:
        case AngelScript::asBC_LDG:
        case AngelScript::asBC_PshG4:
        case AngelScript::asBC_LdGRdR4:
        case AngelScript::asBC_CpyGtoV4:
        case AngelScript::asBC_CpyVtoG4:
        case AngelScript::asBC_SetG4: {
          auto* ptr = reinterpret_cast<void*>(asBC_PTRARG(&bc[n]));
          if (ptr == nullptr)
            break;
          if (auto* prop = func->GetPropertyByGlobalVarPtr(ptr)) {
            refs.props.insert(prop);
            ++refs.prop_groups[prop];
          } else {
            ++refs.strings[ptr];
          }
          break;
        }
        case AngelScript::asBC_CALLSYS: {
          const int func_id = asBC_INTARG(&bc[n]);
          if (func_id > 0) {
            ++refs.func_ids[func_id];
            ++refs.sys_groups[func_id];
          }
          break;
        }
        case AngelScript::asBC_CALL:
        case AngelScript::asBC_CALLINTF: {
          const int func_id = asBC_INTARG(&bc[n]);
          if (func_id > 0)
            ++refs.func_ids[func_id];
          break;
        }
        case AngelScript::asBC_FuncPtr: {
          auto* fn = reinterpret_cast<AngelScript::asCScriptFunction*>(asBC_PTRARG(&bc[n]));
          if (fn != nullptr)
            ++refs.func_ptrs[fn];
          break;
        }
        default:
          break;
        }
        n += static_cast<asUINT>(size);
      }
    }

    template <typename Map, typename OnAdd, typename OnRemove>
    void ApplyCountDelta(const Map& old_refs, const Map& new_refs, OnAdd&& on_add, OnRemove&& on_remove) {
      for (const auto& [key, new_count] : new_refs) {
        const auto it = old_refs.find(key);
        const std::int64_t old_count = it == old_refs.end() ? 0 : it->second;
        for (std::int64_t n = old_count; n < new_count; ++n)
          on_add(key);
        for (std::int64_t n = new_count; n < old_count; ++n)
          on_remove(key);
      }
      for (const auto& [key, old_count] : old_refs) {
        if (new_refs.find(key) != new_refs.end())
          continue;
        for (std::int64_t n = 0; n < old_count; ++n)
          on_remove(key);
      }
    }
  } // namespace

  void SynchronizeByteCodeReferences(AngelScript::asIScriptFunction* func, const asDWORD* old_code,
                                     asUINT old_length) {
    if (func == nullptr || old_code == nullptr)
      return;
    auto* script_func = static_cast<AngelScript::asCScriptFunction*>(func);
    if (script_func->scriptData == nullptr || script_func->engine == nullptr)
      return;
    auto& code = script_func->scriptData->byteCode;
    auto* engine = script_func->engine;
    asDWORD* new_code = code.AddressOf();
    const asUINT new_length = code.GetLength();
    if (new_code == nullptr)
      return;

    CodeReferences old_refs;
    CodeReferences new_refs;
    ScanCodeReferences(script_func, old_code, old_length, old_refs);
    ScanCodeReferences(script_func, new_code, new_length, new_refs);

    ApplyCountDelta(
        old_refs.obj_types, new_refs.obj_types,
        [](const AngelScript::asCObjectType* type) { const_cast<AngelScript::asCObjectType*>(type)->AddRefInternal(); },
        [](const AngelScript::asCObjectType* type) {
          const_cast<AngelScript::asCObjectType*>(type)->ReleaseInternal();
        });
    ApplyCountDelta(
        old_refs.func_ptrs, new_refs.func_ptrs,
        [](const AngelScript::asCScriptFunction* fn) {
          const_cast<AngelScript::asCScriptFunction*>(fn)->AddRefInternal();
        },
        [](const AngelScript::asCScriptFunction* fn) {
          const_cast<AngelScript::asCScriptFunction*>(fn)->ReleaseInternal();
        });
    ApplyCountDelta(
        old_refs.func_ids, new_refs.func_ids,
        [engine](int id) {
          if (static_cast<asUINT>(id) < engine->scriptFunctions.GetLength()) {
            if (auto* fn = engine->scriptFunctions[static_cast<asUINT>(id)])
              fn->AddRefInternal();
          }
        },
        [engine](int id) {
          if (static_cast<asUINT>(id) < engine->scriptFunctions.GetLength()) {
            if (auto* fn = engine->scriptFunctions[static_cast<asUINT>(id)])
              fn->ReleaseInternal();
          }
        });
    ApplyCountDelta(
        old_refs.sys_groups, new_refs.sys_groups,
        [engine](int id) {
          if (auto* group = engine->FindConfigGroupForFunction(id))
            group->AddRef();
        },
        [engine](int id) {
          if (auto* group = engine->FindConfigGroupForFunction(id))
            group->Release();
        });
    ApplyCountDelta(
        old_refs.prop_groups, new_refs.prop_groups,
        [engine](AngelScript::asCGlobalProperty* prop) {
          if (auto* group = engine->FindConfigGroupForGlobalVar(prop->id))
            group->AddRef();
        },
        [engine](AngelScript::asCGlobalProperty* prop) {
          if (auto* group = engine->FindConfigGroupForGlobalVar(prop->id))
            group->Release();
        });
    for (auto* prop : new_refs.props) {
      if (old_refs.props.find(prop) == old_refs.props.end())
        prop->AddRef();
    }
    for (auto* prop : old_refs.props) {
      if (new_refs.props.find(prop) == new_refs.props.end())
        prop->Release();
    }

    std::unordered_map<void*, std::vector<void*>> string_replacements;
    if (engine->stringFactory != nullptr) {
      for (const auto& [ptr, new_count] : new_refs.strings) {
        const auto it = old_refs.strings.find(ptr);
        const std::int64_t old_count = it == old_refs.strings.end() ? 0 : it->second;
        for (std::int64_t n = old_count; n < new_count; ++n) {
          asCString str;
          asUINT length = 0;
          if (engine->stringFactory->GetRawStringData(ptr, nullptr, &length) < 0)
            continue;
          str.SetLength(length);
          engine->stringFactory->GetRawStringData(ptr, str.AddressOf(), &length);
          void* replacement =
              const_cast<void*>(engine->stringFactory->GetStringConstant(str.AddressOf(), length));
          if (replacement != nullptr && replacement != ptr)
            string_replacements[ptr].push_back(replacement);
        }
        for (std::int64_t n = new_count; n < old_count; ++n)
          engine->stringFactory->ReleaseStringConstant(ptr);
      }
      for (const auto& [ptr, old_count] : old_refs.strings) {
        if (new_refs.strings.find(ptr) != new_refs.strings.end())
          continue;
        for (std::int64_t n = 0; n < old_count; ++n)
          engine->stringFactory->ReleaseStringConstant(ptr);
      }
    }

    if (!string_replacements.empty()) {
      std::unordered_map<void*, std::size_t> next_replacement;
      for (asUINT n = 0; n < new_length;) {
        const auto op = static_cast<AngelScript::asEBCInstr>(*reinterpret_cast<const asBYTE*>(&new_code[n]));
        if (static_cast<asUINT>(op) >= AngelScript::asBC_MAXBYTECODE)
          break;
        const auto size = AngelScript::asBCTypeSize[AngelScript::asBCInfo[static_cast<asUINT>(op)].type];
        if (size <= 0 || n + static_cast<asUINT>(size) > new_length)
          break;
        switch (op) {
        case AngelScript::asBC_PGA:
        case AngelScript::asBC_PshGPtr:
        case AngelScript::asBC_LDG:
        case AngelScript::asBC_PshG4:
        case AngelScript::asBC_LdGRdR4:
        case AngelScript::asBC_CpyGtoV4:
        case AngelScript::asBC_CpyVtoG4:
        case AngelScript::asBC_SetG4: {
          auto* ptr = reinterpret_cast<void*>(asBC_PTRARG(&new_code[n]));
          const auto replacement_it = string_replacements.find(ptr);
          if (replacement_it != string_replacements.end()) {
            auto& next = next_replacement[ptr];
            if (next < replacement_it->second.size())
              asBC_PTRARG(&new_code[n]) =
                  static_cast<asPWORD>(reinterpret_cast<asPWORD>(replacement_it->second[next++]));
          }
          break;
        }
        default:
          break;
        }
        n += static_cast<asUINT>(size);
      }
    }
  }

  void TransformByteCode(AngelScript::asIScriptFunction* func) {
    if (func == nullptr)
      return;
    auto* script_func = static_cast<AngelScript::asCScriptFunction*>(func);
    if (script_func->scriptData == nullptr || script_func->funcType != AngelScript::asFUNC_SCRIPT)
      return;
    if (script_func->engine == nullptr)
      return;

    static char marker;
    const auto marker_key = reinterpret_cast<AngelScript::asPWORD>(&marker);
    if (func->GetUserData(marker_key) != nullptr)
      return;
    func->SetUserData(reinterpret_cast<void*>(1), marker_key);

    for (int pass = 0; pass < 8; ++pass) {
      if (!InlinePass(script_func, script_func->engine))
        break;
    }
    for (int pass = 0; pass < 16; ++pass) {
      if (!UnrollPass(script_func, script_func->engine))
        break;
    }
    (void)BlockUnrollPass(script_func, script_func->engine);
  }

} // namespace base::asjit
