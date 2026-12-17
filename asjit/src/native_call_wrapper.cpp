//
// Created by X-ray on 13/09/2026.
//

#include <angelscript.h>
#include <as_config.h>

#include <cstdint>

// The engine's x64 MSVC call assembly. Kept in its own translation unit so the caller's /EHsc
// analysis cannot conclude that the call is non-throwing by looking through this wrapper.
extern "C" AngelScript::asQWORD CallX64(const AngelScript::asQWORD* args,
                                        const AngelScript::asQWORD* float_args, int param_size,
                                        AngelScript::asQWORD func);

namespace base::asjit::runtime {

  AngelScript::asQWORD CallX64OnBehalf(const AngelScript::asQWORD* args,
                                       const AngelScript::asQWORD* float_args, int param_size,
                                       AngelScript::asQWORD func) {
    return CallX64(args, float_args, param_size, func);
  }

} // namespace base::asjit::runtime
