//
// Created by X-ray on 13/09/2026.
//

#include <angelscript.h>
#include <as_config.h>
#include <as_context.h>

#include <bit>
#include <cstdint>
#include <type_traits>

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

  namespace {
    template <typename Ret, typename... Args>
    std::uint64_t InvokeNativeFast(AngelScript::asSVMRegisters* regs, std::uintptr_t func,
                                   Args... args) noexcept {
      try {
        auto* target = reinterpret_cast<Ret (*)(Args...)>(func);
        if constexpr (std::is_void_v<Ret>) {
          target(args...);
          return 0;
        } else if constexpr (std::is_same_v<Ret, float>) {
          return static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(target(args...)));
        } else if constexpr (std::is_same_v<Ret, double>) {
          return std::bit_cast<std::uint64_t>(target(args...));
        } else {
          return static_cast<std::uint64_t>(target(args...));
        }
      } catch (...) {
        reinterpret_cast<AngelScript::asCContext*>(regs->ctx)->HandleAppException();
        return 0;
      }
    }
  } // namespace

#define ASJIT_FAST_CALL_0(SUFFIX, RET)                                                                    \
  std::uint64_t CallNativeFast##SUFFIX(AngelScript::asSVMRegisters* regs, std::uintptr_t func) noexcept { \
    return InvokeNativeFast<RET>(regs, func);                                                             \
  }
#define ASJIT_FAST_CALL_1(SUFFIX, RET)                                                                    \
  std::uint64_t CallNativeFast##SUFFIX(AngelScript::asSVMRegisters* regs, std::uintptr_t func,            \
                                       std::uint64_t a0) noexcept {                                       \
    return InvokeNativeFast<RET>(regs, func, a0);                                                         \
  }
#define ASJIT_FAST_CALL_2(SUFFIX, RET)                                                                    \
  std::uint64_t CallNativeFast##SUFFIX(AngelScript::asSVMRegisters* regs, std::uintptr_t func,            \
                                       std::uint64_t a0, std::uint64_t a1) noexcept {                     \
    return InvokeNativeFast<RET>(regs, func, a0, a1);                                                     \
  }

  ASJIT_FAST_CALL_0(0, std::uint64_t)
  ASJIT_FAST_CALL_1(1, std::uint64_t)
  ASJIT_FAST_CALL_2(2, std::uint64_t)
  ASJIT_FAST_CALL_0(F0, float)
  ASJIT_FAST_CALL_1(F1, float)
  ASJIT_FAST_CALL_2(F2, float)
  ASJIT_FAST_CALL_0(D0, double)
  ASJIT_FAST_CALL_1(D1, double)
  ASJIT_FAST_CALL_2(D2, double)

#undef ASJIT_FAST_CALL_0
#undef ASJIT_FAST_CALL_1
#undef ASJIT_FAST_CALL_2

} // namespace base::asjit::runtime
