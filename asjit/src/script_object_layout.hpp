//
// Created by X-ray on 13/09/2026.
//

#pragma once

#include <angelscript.h>
#include <as_config.h>

namespace AngelScript {
  class asCScriptEngine;
}

#include <as_scriptobject.h>

#include <cstdint>

// asCScriptObject keeps objType public for JIT use, but refCount and the gcFlag bitfield are
// protected. A derived probe reads their offsets without reproducing the layout by hand.
namespace base::asjit {
  namespace detail {
    struct ScriptObjectProbe : AngelScript::asCScriptObject {
      static std::int32_t RefCountOffset() noexcept {
        alignas(ScriptObjectProbe) unsigned char storage[sizeof(ScriptObjectProbe)];
        auto* probe = reinterpret_cast<ScriptObjectProbe*>(storage);
        return static_cast<std::int32_t>(reinterpret_cast<unsigned char*>(&probe->refCount) - storage);
      }

      static std::int32_t IsDestructCalledOffset() noexcept {
        alignas(ScriptObjectProbe) unsigned char storage[sizeof(ScriptObjectProbe)];
        auto* probe = reinterpret_cast<ScriptObjectProbe*>(storage);
        return static_cast<std::int32_t>(reinterpret_cast<unsigned char*>(&probe->isDestructCalled) - storage);
      }

      static std::int32_t ExtraOffset() noexcept {
        alignas(ScriptObjectProbe) unsigned char storage[sizeof(ScriptObjectProbe)];
        auto* probe = reinterpret_cast<ScriptObjectProbe*>(storage);
        return static_cast<std::int32_t>(reinterpret_cast<unsigned char*>(&probe->extra) - storage);
      }
    };
  } // namespace detail

  inline const std::int32_t kOffScriptObjectRefCount = detail::ScriptObjectProbe::RefCountOffset();
  // gcFlag and hasRefCountReachedZero are the two low bits of the byte before isDestructCalled.
  inline const std::int32_t kOffScriptObjectFlags = detail::ScriptObjectProbe::IsDestructCalledOffset() - 1;
  inline const std::int32_t kOffScriptObjectIsDestructCalled = detail::ScriptObjectProbe::IsDestructCalledOffset();
  inline const std::int32_t kOffScriptObjectExtra = detail::ScriptObjectProbe::ExtraOffset();
  inline constexpr unsigned char kScriptObjectGcFlag = 1u;
  inline constexpr unsigned char kScriptObjectHasReachedZero = 2u;
} // namespace base::asjit
