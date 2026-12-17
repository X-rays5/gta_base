# Internal-header optimization opportunities

The internal headers under the vendored AngelScript source tree are now allowed and used by asjit
(private include path from `vendor/angelscript.cmake`). The following were the largest
opportunities identified before that change; status notes record what has since been implemented.

Implemented so far: direct Win64 system-call marshalling for `CALLSYS`/`Thiscall1` with fused
argument loads up to five integer/floating-point arguments (section 2), inline script call frames
and native-to-native calls for `CALL`, virtual `CALLINTF`, and bound-delegate `CallPtr` (section 1),
inline `RET` frame pop, inline `SUSPEND`/line-callback handling with strict and fast block variants,
context-flag post-call checks (section 5), length-changing inlining and 4x loop unrolling for both
canonical counted loops and branch-carrying/unconditional-back-edge loops with bytecode reference
rebalancing (section 4), CFG liveness/copy coalescing/dead-store elimination, per-function
heap-variable metadata in the code header, and inline script-object addref/release fast paths
including simple last-reference destruction (section 3). The remaining bullets are still open.

## 1. Inline script call frames and a native-to-native calling convention

Using `as_context.h`, `as_scriptfunction.h`, and `as_scriptfunction.cpp` internals:

- Push and pop `asCContext::m_callStack` frames inline in generated code instead of calling
  `CallScriptFunction`/`CallInterfaceMethod` and `PopCallState`. `CallScriptFunction` is currently
  the dominant cost of `script_calls`, `recursion`, `switch_heavy`, and method-heavy rows.
  *Implemented for compiled `CALL` and virtual-method `CALLINTF` fast paths; slow paths still use
  the engine routines.*
- Use `asCScriptFunction::scriptData->stackNeeded`, `variableSpace`, `variables`, `objectType`,
  `DoesReturnOnStack()` and `GetSpaceNeededForArguments()` to lay out callee frames directly and
  share register state with callers. This enables a custom compiled-to-compiled ABI, leaf-call fast
  paths, tail calls, and inlining of small functions (e.g. `Leaf`, `Classify`, getters).
  *Frame setup fast path implemented; scalar and reference-parameter script functions are inlined,
  while tail calls and a custom compiled-to-compiled register ABI remain open.*
- Read `m_regs`, `m_currentFunction`, `m_callStack.GetLength()` and saved frame pointers directly
  so `asBC_RET` can be translated by default with an inline outermost/pushed-state test, replacing
  the expensive `GetCallStateRegisters` predicate and allowing flush-free native returns.
  *Implemented; `RET` is on by default.*
- Resolve `CALLINTF`/virtual method targets directly via `asCObjectType::virtualFunctionTable`,
  `interfaceVFTOffsets`, and interface lists, with a per-call-site inline cache keyed on the object
  type. This bypasses `CallInterfaceMethod`'s per-call interface scan and resolution overhead.
  *Virtual-method vtable lookup implemented; interface-method scanning and inline caching remain open.*

## 2. Direct native system-call marshalling

Using `as_callfunc.h`, `as_scriptfunction.h`, and `as_scriptengine.h`:

- `asCScriptFunction` exposes each registered function's `sysFuncIntf` and native function pointer.
  Emitting direct calls to simple Win64-ABI (`asCALL_CDECL`, `asCALL_STDCALL`/method) natives would
  eliminate `CallSystemFunction` dispatch and argument marshalling. This is the largest remaining
  gap versus angelsea on `native_calls`, `generic_calls`, `tick_*`, and array/string/dictionary
  method calls.
- Inline simple property getters/setters and common math/native intrinsics at translation time.
  *Implemented for fixed signatures the Win64 ABI expresses directly (`CALLSYS` and `Thiscall1`);
  generic/variadic calls, object-by-value parameters and hidden-return-in-memory signatures still
  use `CallSystemFunction`.*
- Reproduce argument/return marshalling for primitives and object references directly in x86-64
  code, keeping the generic path for exotic conventions (`asCALL_THISCALL_OBJFIRST`, varargs).

## 3. Inline handle refcounting and object/type layout access

Using `as_scriptobject.h`, `as_objecttype.h`, and `as_callfunc.h`:

- Read `asCScriptObject`'s reference count and `objType` fields directly, and invoke/copy the
  object header operations inline instead of calling `asIScriptObject::AddRef`/`Release` through
  `AssignScriptHandle`, `ReleaseScriptHandle`, and `CastHandle`. This targets `handles`,
  `handle_guards`, `handle_conversion`, `cast_heavy`, and object constructors/destructors.
- Use `asCObjectType::beh` (`addref`, `release`, `construct`, `destruct`, `copy`, `factory`) and
  `asSTypeBehaviour` to inline `ALLOC`, `FREE`, `COPY`, value-type copy construction and destructor
  calls, and to emit direct `ScriptObject_Construct` sequences. Constructor frame setup has an
  inline helper fast path and last-reference destruction is inlined for simple script classes.
  *Implemented: script-object addref/release fast path is inlined in `REFCPY`/`FREE` and used by the
  runtime helpers, and the last reference of a simple script class (no destructor, object/funcdef
  properties, GC or weakref/user-data extra) is destroyed inline; constructor frame setup has a
  helper fast path. Classes with destructors, GC, weakrefs and `COPY` still take the engine path.*
- Use known property offsets from `asCObjectType` / script data to fold `LoadRObjR`/`LoadVObjR`
  and `RDR*`/`WRTV*` more aggressively, including reducing repeated null guards across basic blocks
  and choosing register promotion for handle variables with proven lifetime.

## 4. Full bytecode rewriting and CFG-level optimization

Using `as_bytecode.h` and `as_scriptfunction.h` (`asCByteCode`, `asCScriptFunction::scriptData`):

- Current in-place optimization is constrained to same-length rewrites because branch offsets, line
  tables, JIT entry offsets and try/catch metadata cannot be updated through the public API. With
  internal bytecode structures, asjit can delete/insert/replace instructions and rebuild labels,
  line cues, and exception tables.
  *Implemented: a length-changing bytecode rewriter rebuilds branch displacements, line/obj-info
  positions, variable slots and stack requirements, used for scalar/reference function inlining and
  4x unrolling of counted loops and branch-carrying/unconditional-back-edge loops, with
  reference-count rebalancing for duplicated/removed reference-owning instructions. CFG liveness,
  copy coalescing, dead-store elimination and jump threading are in the optimizer; full global
  constant propagation, CSE, LICM, tail calls and profile layout remain open.*
- This enables real CFG optimization: global constant propagation, copy propagation, dead-code
  elimination, common-subexpression elimination, loop-invariant code motion, strength reduction
  across blocks, instruction fusion, hot/cold block layout, and branch inversion based on profile
  or layout.
- `scriptData->variables` and temporary-variable metadata give exact frame slots, types, widths,
  and object/heap flags, removing the safe-but-conservative promotion exclusions and allowing
  liveness-driven register allocation and stack-slot coalescing for all variables.

## 5. Native exception, suspension and line-callback handling

Using `as_context.h`, `as_scriptengine.h`, and `as_scriptfunction.h`:

- Access `m_status`, `m_doSuspend`, `m_lineCallback`, `m_needToCleanupArgs`, try/catch tables and
  `SetInternalException` to translate faults, div-by-zero, null dereferences, script exceptions and
  suspension checks inline instead of routing every fault through a hand-back stub and re-entering
  the interpreter. This targets `try_catch_throwing` (now above interpreter parity) and fault-heavy
  code.
- Translate `SUSPEND`/line cues with direct context-state tests and inline try/catch stack unwinding.
  *Implemented: post-call suspend/exception checks read context flags directly, `SUSPEND` runs the
  line callback inline and sets `m_status` on suspension, and script-call frame setup runs the
  line-callback/suspension tail inline; try/catch stack unwinding still goes through the engine.*

## 6. Safer/cheaper caches and lazy compilation

Using `as_scriptfunction.h`, `as_scriptengine.h`, and module data:

- Access engine function tables, module generation/state and `scriptData->jitFunction` directly to
  cache function-id lookups and JIT entry pointers per call site with proper invalidation on module
  discard/recycle. This avoids per-call `GetScriptFunction(id)` and `GetJITFunction()` virtual calls.
  *Implemented for `CallPtr`: script function pointers and delegates to virtual methods resolve the
  target and build its frame inline; per-site caching for `CALL`/interface calls remains open.*
- A per-function heap-variable presence flag is stored in the code header and read by the fast
  call paths from the callee `jitFunction` pointer, avoiding `ClearHeapVariables` calls on functions
  whose variable table contains only scalars/arguments.
- Emit lightweight lazy-compilation trampolines and tie them into engine module lifecycle and JIT
  cleanup, reducing module build cost without fragile bytecode patching, while keeping correctness
  when modules are discarded or functions are recompiled.

## 7. Context register publication reduction

Using `as_context.h` and `asSVMRegisters` layout:

- With direct access to `m_regs` and context state machine, avoid publishing all three mirrored
  registers around calls/exits when the target path is known not to inspect them; keep fields
  coherent only at real interpreter/external boundaries. This targets call-heavy scripts where
  `CALLSYS`, `CALL`, and handle helpers each pay register-store/reload sequences.
