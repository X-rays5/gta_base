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
      auto* context = reinterpret_cast<AngelScript::asCContext*>(regs->ctx);
      std::uint64_t result = 0;
      try {
        auto* target = reinterpret_cast<Ret (*)(Args...)>(func);
        if constexpr (std::is_void_v<Ret>) {
          target(args...);
        } else if constexpr (std::is_same_v<Ret, float>) {
          result = static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(target(args...)));
        } else if constexpr (std::is_same_v<Ret, double>) {
          result = std::bit_cast<std::uint64_t>(target(args...));
        } else {
          result = static_cast<std::uint64_t>(target(args...));
        }
      } catch (...) {
        context->HandleAppException();
      }
      context->m_callingSystemFunction = nullptr;
      return result;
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
#define ASJIT_FAST_CALL_3(SUFFIX, RET)                                                                    \
  std::uint64_t CallNativeFast##SUFFIX(AngelScript::asSVMRegisters* regs, std::uintptr_t func,            \
                                       std::uint64_t a0, std::uint64_t a1, std::uint64_t a2) noexcept {   \
    return InvokeNativeFast<RET>(regs, func, a0, a1, a2);                                                 \
  }
#define ASJIT_FAST_CALL_4(SUFFIX, RET)                                                                    \
  std::uint64_t CallNativeFast##SUFFIX(AngelScript::asSVMRegisters* regs, std::uintptr_t func,            \
                                       std::uint64_t a0, std::uint64_t a1, std::uint64_t a2,              \
                                       std::uint64_t a3) noexcept {                                       \
    return InvokeNativeFast<RET>(regs, func, a0, a1, a2, a3);                                             \
  }

  ASJIT_FAST_CALL_0(0, std::uint64_t)
  ASJIT_FAST_CALL_1(1, std::uint64_t)
  ASJIT_FAST_CALL_2(2, std::uint64_t)
  ASJIT_FAST_CALL_3(3, std::uint64_t)
  ASJIT_FAST_CALL_4(4, std::uint64_t)
  ASJIT_FAST_CALL_0(F0, float)
  ASJIT_FAST_CALL_1(F1, float)
  ASJIT_FAST_CALL_2(F2, float)
  ASJIT_FAST_CALL_3(F3, float)
  ASJIT_FAST_CALL_4(F4, float)
  ASJIT_FAST_CALL_0(D0, double)
  ASJIT_FAST_CALL_1(D1, double)
  ASJIT_FAST_CALL_2(D2, double)
  ASJIT_FAST_CALL_3(D3, double)
  ASJIT_FAST_CALL_4(D4, double)

#undef ASJIT_FAST_CALL_0
#undef ASJIT_FAST_CALL_1
#undef ASJIT_FAST_CALL_2
#undef ASJIT_FAST_CALL_3
#undef ASJIT_FAST_CALL_4

  namespace {
    template <typename Ret, typename... Args>
    std::uint64_t CallNativeTyped(AngelScript::asSVMRegisters* regs, std::uintptr_t func,
                                  Args... args) noexcept {
      return InvokeNativeFast<Ret, Args...>(regs, func, args...);
    }

    template <typename Ret, int Remaining, typename... Args>
    void FillNativeFastLevel(int place, int accumulated, void** table) {
      if constexpr (Remaining == 0) {
        table[accumulated] = reinterpret_cast<void*>(&CallNativeTyped<Ret, Args...>);
      } else {
        FillNativeFastLevel<Ret, Remaining - 1, Args..., std::uint64_t>(place * 2, accumulated, table);
        FillNativeFastLevel<Ret, Remaining - 1, Args..., double>(place * 2, accumulated + place, table);
      }
    }

    template <typename Ret, int Count>
    void FillNativeFastCount(void** table) {
      FillNativeFastLevel<Ret, Count>(1, 0, table);
    }

    struct NativeFastTable {
      static constexpr int kReturnKinds = 2;
      static constexpr int kMaxArgs = 5;
      static constexpr int kCodes = 1 << kMaxArgs;
      void* entries[kReturnKinds][kMaxArgs + 1][kCodes]{};

      NativeFastTable() {
        FillNativeFastCount<std::uint64_t, 0>(entries[0][0]);
        FillNativeFastCount<std::uint64_t, 1>(entries[0][1]);
        FillNativeFastCount<std::uint64_t, 2>(entries[0][2]);
        FillNativeFastCount<std::uint64_t, 3>(entries[0][3]);
        FillNativeFastCount<std::uint64_t, 4>(entries[0][4]);
        FillNativeFastCount<std::uint64_t, 5>(entries[0][5]);
        FillNativeFastCount<double, 0>(entries[1][0]);
        FillNativeFastCount<double, 1>(entries[1][1]);
        FillNativeFastCount<double, 2>(entries[1][2]);
        FillNativeFastCount<double, 3>(entries[1][3]);
        FillNativeFastCount<double, 4>(entries[1][4]);
        FillNativeFastCount<double, 5>(entries[1][5]);
      }
    };

    const NativeFastTable& GetNativeFastTable() {
      static const NativeFastTable table;
      return table;
    }
  } // namespace

  void* SelectNativeFastHelper(int return_kind, int arg_count, int arg_kinds_code) noexcept {
    if (return_kind < 0 || return_kind >= NativeFastTable::kReturnKinds || arg_count < 0 ||
        arg_count > NativeFastTable::kMaxArgs || arg_kinds_code < 0 ||
        arg_kinds_code >= NativeFastTable::kCodes)
      return nullptr;
    return GetNativeFastTable().entries[return_kind][arg_count][arg_kinds_code];
  }

} // namespace base::asjit::runtime
