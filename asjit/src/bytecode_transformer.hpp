//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <angelscript.h>

namespace base::asjit {

  // Length-changing whole-function bytecode passes: function inlining and loop unrolling. Runs before
  // the block translator sees the function, so the translated code sees the rewritten stream.
  void TransformByteCode(AngelScript::asIScriptFunction* func);

  // The engine scans a function's final bytecode at release time to drop the internal references that
  // compiling it took. Passes that duplicate or remove reference-owning instructions must rebalance
  // those references against the pre-pass code, or shutdown double-releases them.
  void SynchronizeByteCodeReferences(AngelScript::asIScriptFunction* func, const AngelScript::asDWORD* old_code,
                                     AngelScript::asUINT old_length);

} // namespace base::asjit
