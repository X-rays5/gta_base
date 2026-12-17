//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <angelscript.h>

namespace base::asjit {

  // Length-changing whole-function bytecode passes: function inlining and loop unrolling. Runs before
  // the block translator sees the function, so the translated code sees the rewritten stream.
  void TransformByteCode(AngelScript::asIScriptFunction* func);

} // namespace base::asjit
