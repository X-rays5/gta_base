//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <angelscript.h>

namespace base::asjit {

  // Rewrites a function's bytecode in place after the engine has completed its own optimization pass.
  // Uses only the published API (GetByteCode returns a mutable pointer) and never changes the
  // instruction count, so branch targets, JIT entry offsets, line tables and try/catch metadata all
  // stay valid without touching the engine's private structures.
  void OptimizeByteCode(AngelScript::asIScriptFunction* func) noexcept;

} // namespace base::asjit
