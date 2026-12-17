//
// Created by X-ray on 13/09/2026.
//

#include "runtime.hpp"

#include "bytecode.hpp"


// The engine's internal headers: the JIT reads the context's call stack and function layout directly.
// They are PRIVATE to this target via vendor/angelscript.cmake.
#include <as_config.h>
#include <as_callfunc.h>
#include <as_context.h>
#include <as_objecttype.h>
#include <as_scriptengine.h>
#include <as_scriptfunction.h>
#include <as_scriptobject.h>

#include "script_object_layout.hpp"

#include <atomic>
#include <bit>
#include <cstdint>

// The engine's x64 MSVC call assembly helpers (defined in as_callfunc_x64_msvc_asm.asm).
extern "C" {
  AngelScript::asDWORD GetReturnedFloat();
  AngelScript::asQWORD GetReturnedDouble();
}

namespace base::asjit::runtime {

  namespace {
    // The common case of asCScriptObject::Release: another reference still exists. The destruction
    // and weak-reference paths stay in the engine through the full virtual call.
    [[nodiscard]] bool TryFastReleaseScriptObject(void* object) noexcept {
      auto* base = static_cast<std::byte*>(object);
      auto* ref_count = reinterpret_cast<int*>(base + kOffScriptObjectRefCount);
      if (std::atomic_ref<int>(*ref_count).load() <= 1)
        return false;
      base[kOffScriptObjectFlags] &= static_cast<std::byte>(~kScriptObjectGcFlag);
      std::atomic_ref<int>(*ref_count).fetch_sub(1);
      return true;
    }

    [[nodiscard]] bool TryFastAddRefScriptObject(void* object) noexcept {
      auto* base = static_cast<std::byte*>(object);
      auto& flags = *reinterpret_cast<unsigned char*>(base + kOffScriptObjectFlags);
      if ((flags & kScriptObjectHasReachedZero) != 0)
        return false;
      flags &= static_cast<unsigned char>(~kScriptObjectGcFlag);
      auto* ref_count = reinterpret_cast<int*>(base + kOffScriptObjectRefCount);
      std::atomic_ref<int>(*ref_count).fetch_add(1);
      return true;
    }
  } // namespace

  // Defined in native_call_wrapper.cpp. A separate translation unit keeps /EHsc's non-throwing
  // assumption for extern "C" CallX64 from propagating to this caller's catch frame.
  AngelScript::asQWORD CallX64OnBehalf(const AngelScript::asQWORD* args,
                                       const AngelScript::asQWORD* float_args, int param_size,
                                       AngelScript::asQWORD func);

  namespace {
    template <typename R>
    R CallIntegerArgs(std::uintptr_t func, int slots, const std::uint64_t* values) {
      switch (slots) {
      case 0:
        return reinterpret_cast<R (*)()>(func)();
      case 1:
        return reinterpret_cast<R (*)(std::uint64_t)>(func)(values[0]);
      case 2:
        return reinterpret_cast<R (*)(std::uint64_t, std::uint64_t)>(func)(values[0], values[1]);
      case 3:
        return reinterpret_cast<R (*)(std::uint64_t, std::uint64_t, std::uint64_t)>(func)(
            values[0], values[1], values[2]);
      case 4:
        return reinterpret_cast<R (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t)>(
            func)(values[0], values[1], values[2], values[3]);
      default:
        return R{};
      }
    }
  } // namespace

  std::uint64_t CallNativeGuard(AngelScript::asSVMRegisters* regs, std::uintptr_t func,
                                const NativeCallArgs* args) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    std::uint64_t result = 0;
    try {
      if (args->fast_int_args != 0) {
        const int slots = args->param_size_bytes / 8;
        if (args->return_kind == 1)
          result = static_cast<std::uint32_t>(CallIntegerArgs<float>(func, slots, args->all));
        else if (args->return_kind == 2)
          result = std::bit_cast<std::uint64_t>(CallIntegerArgs<double>(func, slots, args->all));
        else
          result = CallIntegerArgs<std::uint64_t>(func, slots, args->all);
      } else {
        auto ret = static_cast<std::uint64_t>(CallX64OnBehalf(
            reinterpret_cast<const AngelScript::asQWORD*>(args->all),
            reinterpret_cast<const AngelScript::asQWORD*>(args->floats), args->param_size_bytes,
            static_cast<AngelScript::asQWORD>(func)));
        if (args->return_kind == 1)
          ret = static_cast<AngelScript::asDWORD>(GetReturnedFloat());
        else if (args->return_kind == 2)
          ret = static_cast<std::uint64_t>(GetReturnedDouble());
        result = ret;
      }
    } catch (...) {
      context->HandleAppException();
    }
    context->m_callingSystemFunction = nullptr;
    return result;
  }

  void ClearHeapVariables(AngelScript::asSVMRegisters* regs) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    auto* function = context->m_currentFunction;
    if (function == nullptr || function->scriptData == nullptr)
      return;
    asDWORD* fp = context->m_regs.stackFramePointer;
    const auto& variables = function->scriptData->variables;
    for (AngelScript::asUINT n = variables.GetLength(); n-- > 0;) {
      auto* var = variables[n];
      if (var->stackOffset <= 0)
        continue;
      if (var->onHeap && (var->type.IsObject() || var->type.IsFuncdef()))
        *reinterpret_cast<asPWORD*>(&fp[-var->stackOffset]) = 0;
    }
  }

  void InvokeSystemFunction(AngelScript::asSVMRegisters* regs, int function_id) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);

    // The one line that is not a reuse. The interpreter pops the arguments off its own local stack
    // pointer and publishes that later; a compiled block keeps the stack pointer in a register, so
    // the register block is what has to be advanced instead - by the same count, which is what the
    // engine's return value is: the number of `asDWORD`s of argument and object pointer the call
    // consumed. `CallSystemFunction` never writes the field itself, in either of its two branches, so
    // this cannot compound with anything.
    regs->stackPointer += AngelScript::CallSystemFunction(function_id, context);
  }

  void ReleaseObject(void* engine, void* object, const void* type) noexcept {
    const auto* type_info = static_cast<const AngelScript::asITypeInfo*>(type);
    // Script classes are asIScriptObject; their release behaviour is a thunk that calls Release().
    // Calling it directly skips the engine lookup and generic thunk on the hot handle path.
    if ((type_info->GetFlags() & AngelScript::asOBJ_SCRIPT_OBJECT) != 0 &&
        (type_info->GetFlags() & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) == 0) {
      if (object != nullptr && !TryFastReleaseScriptObject(object))
        static_cast<AngelScript::asIScriptObject*>(object)->Release();
      return;
    }
    static_cast<AngelScript::asIScriptEngine*>(engine)->ReleaseScriptObject(object, type_info);
  }

  bool ReturnFromScriptFunction(AngelScript::asSVMRegisters* regs, std::int32_t stack_words) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);

    // The interpreter's own predicate, asked rather than reproduced: it reads
    // `m_callStack[len - CALLSTACK_FRAME_SIZE]` and finishes the execution when that saved frame
    // pointer is null (as_context.cpp:2429). `GetCallStateRegisters` at stack level 1 reads the same
    // element and reports the case as `asNO_FUNCTION` - and reports a level that does not exist as
    // `asINVALID_ARG`, which is the *other* way the interpreter finishes, its call stack having one
    // frame and no saved one behind it. Both are the early return; every other exit from that
    // function is `asSUCCESS`.
    //
    // Reporting rather than deciding is what makes this safe in the direction that matters. A failure
    // to serialise one of the two pointers - the only other way that function returns non-zero - is
    // also read as "hand it back", and handing a return back to the interpreter is always correct:
    // the instruction has no side effect here, so the VM re-runs it and reaches the outcome this
    // could not.
    if (context->AngelScript::asCContext::GetCallStateRegisters(1, nullptr, nullptr, nullptr, nullptr, nullptr) !=
        AngelScript::asSUCCESS)
      return false;

    // The engine's own frame pop, which is the whole of what the interpreter does here apart from
    // reading the registers back out. It restores `programPointer`, `stackPointer` and
    // `stackFramePointer` into `m_regs`, which *is* the register block this was handed - so there is
    // nothing to copy back, and the block's exit publishes nothing for the same reason a translated
    // call's does: the registers no longer describe the function that is leaving.
    context->PopCallState();

    // The one line the interpreter writes itself, because only it knows the instruction's own word.
    // It is the caller's arguments, popped from the caller's stack.
    regs->stackPointer += stack_words;
    return true;
  }

  namespace {
    constexpr AngelScript::asUINT kMaxDirectCallDepth = 64;

    // Runs a freshly entered script frame natively if its function is compiled. Returns true when it
    // ran to a RET and the frame was popped again; false leaves the caller to hand control to the VM.
    bool RunCompiledCallee(AngelScript::asSVMRegisters* regs, AngelScript::asIScriptFunction* function) noexcept {
      thread_local int direct_call_depth = 0;
      auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
      if (!function || regs->doProcessSuspend)
        return false;

      if (direct_call_depth >= static_cast<int>(kMaxDirectCallDepth))
        return false;

      const auto jit = static_cast<AngelScript::asCScriptFunction*>(function)->asCScriptFunction::GetJITFunction();
      if (jit == nullptr)
        return false;

      // The callee's bytecode starts with the asBC_JitEntry whose pointer argument names the compiled
      // entry block. If the function had no entry there, leave it to the interpreter.
      auto* const program = regs->programPointer;
      if (program == nullptr || *reinterpret_cast<const AngelScript::asBYTE*>(program) != AngelScript::asBC_JitEntry)
        return false;
      const auto jit_arg = static_cast<AngelScript::asPWORD>(asBC_PTRARG(program));
      if (jit_arg == 0)
        return false;

      const auto depth = context->m_callStack.GetLength();
      ++direct_call_depth;
      jit(regs, jit_arg);
      --direct_call_depth;

      // A translated RET popped this frame and restored the caller's state; the caller can continue.
      if (context->m_callStack.GetLength() < depth)
        return context->m_status == AngelScript::asEXECUTION_ACTIVE;

      // If the callee handed off to the interpreter (suspend, exception, unsupported instruction) the
      // VM owns the rest. Only a stop on a RET can be completed here.
      if (regs->doProcessSuspend || regs->programPointer == nullptr ||
          *reinterpret_cast<const AngelScript::asBYTE*>(regs->programPointer) != AngelScript::asBC_RET)
        return false;

      const auto stack_words = static_cast<std::int32_t>(asBC_WORDARG0(regs->programPointer));
      context->PopCallState();
      regs->stackPointer += stack_words;
      return true;
    }
  } // namespace

  bool EnterScriptFunction(AngelScript::asSVMRegisters* regs, void* engine, int function_id) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    auto* function = static_cast<AngelScript::asCScriptEngine*>(engine)->GetScriptFunction(function_id);

    // The id is the instruction's argument and indexes the same engine-wide table the interpreter's own
    // handler indexes, so this is the identifier the compiler wrote met by the one the engine issued.
    // The interpreter asserts the result is not null rather than testing it, and it cannot be null for
    // any bytecode the compiler emits. Returning false leaves the published registers describing the
    // call site, so the VM resumes the caller at the instruction after the call - which is the wrong
    // thing to do, and is deliberately the *last* wrong thing: the alternative is dereferencing the
    // null inside the engine, and the resume point is one the caller can survive.
    if (function == nullptr)
      return false;

    context->CallScriptFunction(function);
    return RunCompiledCallee(regs, function);
  }

  bool EnterInterfaceMethod(AngelScript::asSVMRegisters* regs, void* engine, int function_id) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    auto* function = static_cast<AngelScript::asCScriptEngine*>(engine)->GetScriptFunction(function_id);

    // The two null tests are the interpreter's, in its order, and they are not the same test: one is
    // the compiler having issued an id the table does not hold, the other - inside the engine's routine
    // - is the script having called a method on a null handle, which is a script-visible error rather
    // than a broken id. Folding them together would report a null-object access for a fault that is
    // not one.
    //
    // Unlike its sibling, a null in the second test is not a reason to leave: the engine routine has
    // already raised the exception by then, and the VM has to be given the chance to unwind - which it
    // gets, because this returns to the `asBC_JitEntry` that entered the block and that handler checks
    // the status before dispatching anything else.
    if (function == nullptr)
      return false;

    context->CallInterfaceMethod(function);
    return RunCompiledCallee(regs, context->asCContext::GetFunction(0));
  }

  void ReleaseScriptHandle(void* object) noexcept {
    if (object != nullptr && !TryFastReleaseScriptObject(object))
      static_cast<AngelScript::asIScriptObject*>(object)->Release();
  }

  void ReleaseSimpleScriptObject(void* object, const void* type) noexcept {
    auto* base = static_cast<std::byte*>(object);
    auto* flags = reinterpret_cast<unsigned char*>(base + kOffScriptObjectFlags);
    *flags = static_cast<unsigned char>(*flags & ~kScriptObjectGcFlag);
    base[kOffScriptObjectIsDestructCalled] = static_cast<std::byte>(1);
    auto* ref_count = reinterpret_cast<int*>(base + kOffScriptObjectRefCount);
    std::atomic_ref<int>(*ref_count).fetch_sub(1);
    *flags = static_cast<unsigned char>(*flags | kScriptObjectHasReachedZero);
    const_cast<AngelScript::asCObjectType*>(static_cast<const AngelScript::asCObjectType*>(type))->Release();
#ifdef WIP_16BYTE_ALIGN
    AngelScript::userFreeAligned(object);
#else
    AngelScript::userFree(object);
#endif
  }

  void AssignScriptHandle(void** destination, void* source) noexcept {
    if (*destination != nullptr && !TryFastReleaseScriptObject(*destination))
      static_cast<AngelScript::asIScriptObject*>(*destination)->Release();
    if (source != nullptr && !TryFastAddRefScriptObject(source))
      static_cast<AngelScript::asIScriptObject*>(source)->AddRef();
    *destination = source;
  }

  void AssignHandle(void* raw_engine, void** destination, void* source, const void* type) noexcept {
    auto* engine = static_cast<AngelScript::asIScriptEngine*>(raw_engine);
    const auto* type_info = static_cast<const AngelScript::asITypeInfo*>(type);

    if ((type_info->GetFlags() & AngelScript::asOBJ_SCRIPT_OBJECT) != 0 &&
        (type_info->GetFlags() & (AngelScript::asOBJ_NOCOUNT | AngelScript::asOBJ_VALUE)) == 0) {
      AssignScriptHandle(destination, source);
      return;
    }

    // The order is the interpreter's, and the store has to be last: the old value in the destination
    // is what is being released, and writing the new one over it first would lose the only reference
    // to it. The same two calls in the other order would leak every handle a script ever reassigns.
    engine->ReleaseScriptObject(*destination, type_info);
    engine->AddRefScriptObject(source, type_info);

    *destination = source;
  }

  void CastHandle(AngelScript::asSVMRegisters* regs, void* engine, const void* target_type) noexcept {
    auto* script_engine = static_cast<AngelScript::asIScriptEngine*>(engine);

    // The operand is one level of indirection away from the object: the stack slot holds the address
    // of the handle variable, and the variable holds the object. Reading the slot as the object would
    // take the address of a local for an object pointer and hand it to the type test.
    auto** slot = *reinterpret_cast<void***>(regs->stackPointer);

    // Two null tests in one condition, which is the interpreter's own `a && *a` and is not one test
    // written twice: the first is a handle with no addressable slot, the second a slot holding
    // nothing. Neither is an error - a cast that does not match is a null *result*, which the compiler
    // has already arranged by writing null where the cast's value goes - so both fall through to the
    // failure path below rather than raising anything.
    if (slot != nullptr && *slot != nullptr) {
      auto* object = static_cast<AngelScript::asIScriptObject*>(*slot);

      // The type the object is, and the type the instruction names. Both are re-resolved here rather
      // than resolved once while translating, and for the same reason the call translations re-read
      // their id: a script class belongs to a module, and discarding that module returns its type id
      // to the pool for another type to take. A pointer kept from translation time would be another
      // type's answers, not a stale pointer that crashes.
      const auto* from = object->GetObjectType();
      const auto* to = static_cast<const AngelScript::asITypeInfo*>(target_type);

      // The one place this is not a transcription of the handler. `GetObjectTypeFromTypeId` - the
      // internal lookup the handler uses - additionally discards a type that is not an object type,
      // and this does not. It cannot matter for any type id the compiler can put in this instruction:
      // the handler asserts both are script types, and the two lookups agree for those. For anything
      // else the extra null would only have reached the same answer, because `Implements` and
      // `DerivesFrom` compare against `to` and never dereference it - and the second of the two
      // compares `this`, which is an object type and so cannot be the null.
      if (from != nullptr && to != nullptr &&
          (from == to || from->Implements(to) || from->DerivesFrom(to))) {
        // The object is published *before* the reference is taken, in the handler's order, and the
        // object type is cleared rather than set: the register now holds a pointer the engine has
        // counted, and marking it as a typed object would tell the consumer to manage what has
        // already been managed.
        regs->objectType = nullptr;
        regs->objectRegister = object;

        // On the failure path the object register is left exactly as it is, which is what the handler
        // does and what its `asASSERT(m_regs.objectRegister == 0)` records: the register is already
        // null wherever a cast can be reached, so clearing it here would be a store the interpreter
        // does not make. Matching that is the point - a translation that tidied it up would be
        // changing an observable the interpreter leaves alone.
        if ((from->GetFlags() & AngelScript::asOBJ_SCRIPT_OBJECT) != 0) {
          if (!TryFastAddRefScriptObject(object))
            object->AddRef();
        } else {
          script_engine->AddRefScriptObject(object, from);
        }
      }
    }

    // Unconditional, and after the work rather than before it, which is the handler's order too: the
    // slot is still needed above, and a cast whose type test runs on an advanced stack pointer would
    // be reading the next expression's temporary.
    regs->stackPointer += AS_PTR_SIZE;
  }

  bool AllocateScriptObject(AngelScript::asSVMRegisters* regs, void* engine, const void* type, int constructor_id) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    auto* allocator = static_cast<AngelScript::asCScriptEngine*>(engine);
    auto* object_type = static_cast<AngelScript::asCObjectType*>(const_cast<void*>(type));

    // The allocation and the pre-initialisation, in the interpreter's order. Neither is a call the
    // script can observe the internals of: the first is the allocator the engine was configured with,
    // and the second writes the type and the initial reference count into the memory it returned. The
    // constructor that follows is what gives the object its value, and it is entered exactly the way
    // `asBC_CALL` enters a callee - the engine builds its frame and the VM resumes inside it.
    auto* memory = static_cast<AngelScript::asDWORD*>(allocator->CallAlloc(object_type));
    AngelScript::ScriptObject_Construct(object_type, reinterpret_cast<AngelScript::asCScriptObject*>(memory));

    // Re-resolved at the call, not baked alongside the published arguments: ids are recycled when a
    // module is discarded, which is the same reason the two call translations above do this here rather
    // than at translation time. A null means the compiler named an id the table no longer holds, which
    // the interpreter asserts cannot happen; returning leaves the instruction half-done but the context
    // intact, which is the failure this component can survive and dereferencing is not.
    auto* constructor = allocator->GetScriptFunction(constructor_id);
    if (constructor == nullptr)
      return false;

    // The caller reserved a slot for the new object's address, and where it sits is a function of the
    // constructor's signature - which is the engine's answer to give, not this component's to work out.
    // The store is what makes `this` inside the constructor point at the object.
    auto** slot = *reinterpret_cast<AngelScript::asDWORD***>(
        regs->stackPointer + constructor->GetSpaceNeededForArguments());
    if (slot != nullptr)
      *slot = memory;

    // Then the object's own address goes on the stack, which is what the constructor's frame will find
    // as its object pointer.
    regs->stackPointer -= AS_PTR_SIZE;
    *reinterpret_cast<AngelScript::asPWORD*>(regs->stackPointer) = reinterpret_cast<AngelScript::asPWORD>(memory);

    // The instruction is four dwords wide - the opcode, the type and the constructor's id - and this is
    // the interpreter's own `l_bc += 2+AS_PTR_SIZE` written against the context's copy of the pointer,
    // because the call below records it as this frame's resume point.
    regs->programPointer += 2 + AS_PTR_SIZE;

    // Fast frame setup mirroring CallScriptFunction + PrepareScriptFunction for the common case: the
    // call stack grows within its existing capacity, the current stack block has room, and no line
    // callback/suspend processing is due. Everything else falls back to the engine routine.
    bool frame_ready = false;
    if (constructor->funcType == AngelScript::asFUNC_SCRIPT && constructor->scriptData != nullptr &&
        !context->m_regs.doProcessSuspend) {
      const asUINT old_length = context->m_callStack.GetLength();
      auto* const stack_blocks = context->m_stackBlocks.AddressOf();
      if (stack_blocks != nullptr && old_length < context->m_callStack.GetCapacity()) {
        asDWORD* const old_stack_pointer = context->m_regs.stackPointer;
        const asUINT need_size = constructor->scriptData->stackNeeded;
        if (old_stack_pointer - (need_size + RESERVE_STACK) >= stack_blocks[context->m_stackIndex]) {
          asPWORD frame[5] = {
              reinterpret_cast<asPWORD>(context->m_regs.stackFramePointer),
              reinterpret_cast<asPWORD>(context->m_currentFunction),
              reinterpret_cast<asPWORD>(context->m_regs.programPointer),
              reinterpret_cast<asPWORD>(context->m_regs.stackPointer),
              static_cast<asPWORD>(context->m_stackIndex),
          };
          auto* const target = context->m_callStack.AddressOf() + old_length;
          for (int i = 0; i < 5; ++i)
            target[i] = frame[i];
          context->m_callStack.SetLengthNoAllocate(old_length + CALLSTACK_FRAME_SIZE);

          context->m_currentFunction = constructor;
          context->m_regs.programPointer = constructor->scriptData->byteCode.AddressOf();
          context->m_regs.stackFramePointer = context->m_regs.stackPointer;

          const auto& variables = constructor->scriptData->variables;
          for (AngelScript::asUINT n = variables.GetLength(); n-- > 0;) {
            const auto* var = variables[n];
            if (var->stackOffset <= 0)
              continue;
            if (var->onHeap && (var->type.IsObject() || var->type.IsFuncdef()))
              *reinterpret_cast<asPWORD*>(&context->m_regs.stackFramePointer[-var->stackOffset]) = 0;
          }
          context->m_regs.stackPointer -= constructor->scriptData->variableSpace;
          frame_ready = true;
        }
      }
    }
    if (!frame_ready)
      context->CallScriptFunction(constructor);
    return RunCompiledCallee(regs, constructor);
  }

  void ConstructValueObject(AngelScript::asSVMRegisters* regs, void* engine, const void* type, int constructor_id) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
    auto* allocator = static_cast<AngelScript::asCScriptEngine*>(engine);
    auto* object_type = static_cast<AngelScript::asCObjectType*>(const_cast<void*>(type));

    // Unconditional, and first: the interpreter allocates before it knows whether there is a
    // constructor to call, and a type with no constructor is still a type that needs memory.

    auto* memory = static_cast<AngelScript::asDWORD*>(allocator->CallAlloc(object_type));

    if (constructor_id != 0) {
      // The object's own address goes on top of the stack, below the arguments the caller already
      // pushed, because that is where the marshaller will look for it when the constructor's calling
      // convention needs a `this`. Then the same call the `asBC_CALLSYS` translation makes, whose
      // return value is the count of dwords it consumed - object pointer and arguments together - so
      // the single addition below is both the push and the pop, which is the interpreter's shape too.
      regs->stackPointer -= AS_PTR_SIZE;
      *reinterpret_cast<AngelScript::asPWORD*>(regs->stackPointer) = reinterpret_cast<AngelScript::asPWORD>(memory);

      regs->stackPointer += AngelScript::CallSystemFunction(constructor_id, context);
    }

    // The slot the caller reserved for the new object's address, which is on top of the stack now
    // that the constructor has taken everything below it. The null test is the interpreter's, and it
    // is not defensive: an instruction can be reached with no destination - that is what the guard on
    // the store is for.

    auto** slot = *reinterpret_cast<AngelScript::asDWORD***>(regs->stackPointer);
    regs->stackPointer += AS_PTR_SIZE;
    if (slot != nullptr)
      *slot = memory;

    // The instruction is four dwords wide - the opcode, the type and the constructor's id - which is
    // the interpreter's own `l_bc += 2+AS_PTR_SIZE` written against the context's copy of the pointer.
    // Unlike the script-object branch there is no frame being recorded here, so this is bookkeeping
    // rather than a resume point; it is still done, because the interpreter does it and because the
    // exit below publishes what it leaves behind.
    regs->programPointer += 2 + AS_PTR_SIZE;

    if (!regs->doProcessSuspend)
      return;

    // The published form of the test the interpreter makes against its own private status. It is the
    // *only* one of the interpreter's two questions that can be answered from outside the engine, and
    // answering it is what keeps the exception path exact; the suspension it cannot be told apart
    // from is the VM's to take, at the next point it checks for one.
    if (regs->ctx->GetState() == AngelScript::asEXECUTION_ACTIVE)
      return;

    // Order matters: the memory goes back first and the slot is nulled after, so that a hand-off
    // cannot find a variable pointing at memory the allocator has already taken back. The guard on
    // the store is not in the interpreter, which writes through the slot unconditionally on this path
    // - it is a crash rather than a difference, and reproducing a crash is not fidelity.
    allocator->CallFree(memory);
    if (slot != nullptr)
      *slot = nullptr;
  }

  int EnterFunctionPointer(AngelScript::asSVMRegisters* regs, std::int32_t frame_offset) noexcept {
    auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);

    // The variable is named as a distance below the frame pointer, in the dwords the bytecode counts in,
    // which is the same addressing every frame-relative load in the emitter uses.
    auto* function = *reinterpret_cast<AngelScript::asIScriptFunction**>(
        reinterpret_cast<std::byte*>(regs->stackFramePointer) -
        static_cast<std::ptrdiff_t>(frame_offset) * static_cast<std::ptrdiff_t>(sizeof(AngelScript::asDWORD)));

    // An unbound funcdef and an imported function are both refused here rather than handled, and the two
    // reasons are different. The first - a null - is a script-visible error the interpreter reports by
    // raising `TXT_UNBOUND_FUNCTION` after marking the arguments for the exception handler to clean up;
    // the second is a module-level indirection through a table the published interface does not publish.
    // Neither is reachable through a declaration, and both are reachable by handing the instruction back:
    // nothing above this line has changed anything, so the VM can run its own handler and reach the
    // outcome this cannot. The interpreter's `asASSERT(false)` default for the remaining kinds is left to
    // it for the same reason - a kind this component has no case for is not one it should invent one for.
    if (function == nullptr)
      return 0;

    const auto kind = function->GetFuncType();
    if (kind != AngelScript::asFUNC_SCRIPT && kind != AngelScript::asFUNC_SYSTEM && kind != AngelScript::asFUNC_DELEGATE)
      return 0;

    // `asBC_CallPtr` is one dword, and the interpreter advances the context's program pointer past it
    // before every branch below - so this runs after the kind is known and before anything is called,
    // which is what keeps the hand-back above from leaving a resume point behind.
    regs->programPointer += 1;

    switch (kind) {
    case AngelScript::asFUNC_SCRIPT:
      // A plain script function pointer. The call is the one `asBC_CALL` makes, reached by a different
      // route to the same routine - and the frame is built by the engine there too.
      context->CallScriptFunction(reinterpret_cast<AngelScript::asCScriptFunction*>(function));
      return RunCompiledCallee(regs, function) ? 2 : 1;

    case AngelScript::asFUNC_SYSTEM:
      // A pointer to a registered function. There is no frame to build; the engine's marshaller is
      // entered and hands back the number of dwords it consumed, exactly as `asBC_CALLSYS` reads it.
      regs->stackPointer += AngelScript::CallSystemFunction(function->GetId(), context);
      return 2;

    case AngelScript::asFUNC_DELEGATE: {
      // A method bound to an object, which is the one kind that carries its own receiver: the object
      // pointer is pushed the way an interface call's would be, and the target is then entered by the
      // *interface* route rather than the direct one - which is the interpreter's choice, not an
      // oversight, and is reproduced rather than improved on. The two accessors are the published form
      // of the two fields the interpreter reads directly.
      regs->stackPointer -= AS_PTR_SIZE;
      *reinterpret_cast<AngelScript::asPWORD*>(regs->stackPointer) =
          reinterpret_cast<AngelScript::asPWORD>(function->GetDelegateObject());

      auto* target = function->GetDelegateFunction();
      if (target->GetFuncType() == AngelScript::asFUNC_SYSTEM) {
        regs->stackPointer += AngelScript::CallSystemFunction(target->GetId(), context);
        return 2;
      }
      context->CallInterfaceMethod(reinterpret_cast<AngelScript::asCScriptFunction*>(target));
      return RunCompiledCallee(regs, context->asCContext::GetFunction(0)) ? 2 : 1;
    }

    default:
      return 0;
    }
  }

} // namespace base::asjit::runtime
