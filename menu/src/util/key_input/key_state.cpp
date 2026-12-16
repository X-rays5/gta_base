//
// Created by X-ray on 01/06/2025.
//

#include "key_state.hpp"

#include <algorithm>

namespace base::menu::util {
  KeyState::KeyState(const std::vector<KeyBinding>& bindings, const std::chrono::milliseconds cooldown_ms) : cooldown_ms_(cooldown_ms) {
    for (const auto& [vk_key, gamepad_buttons] : bindings) {
      key_registry_[vk_key] = KeyStateData{false, false, {}};

      if (!gamepad_buttons.empty()) {
        gamepad_bindings_.push_back({vk_key, gamepad_buttons});
      }
    }

    key_event_handler_id_ = kKEY_EVENT_WATCHER->AddKeyEventListener(this);
  }

  KeyState::~KeyState() {
    kKEY_EVENT_WATCHER->RemoveKeyEventListener(key_event_handler_id_);
  }

  bool KeyState::WasKeyPressed(const std::uint32_t key_code) {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    if (const auto it = key_registry_.find(key_code); it != key_registry_.end()) {
      if (auto& [is_down, was_pressed, last_check_time] = it->second; was_pressed) {
        if (!is_down) {
          was_pressed = false;
        }

        if (const auto now = std::chrono::steady_clock::now(); now - last_check_time >= cooldown_ms_) {
          last_check_time = now;
          return true;
        }
      }
    }

    return false;
  }

  bool KeyState::IsKeyDown(const std::uint32_t key_code) {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    if (const auto it = key_registry_.find(key_code); it != key_registry_.end()) {
      if (auto& [is_down, _, last_check_time] = it->second; is_down) {
        if (const auto now = std::chrono::steady_clock::now(); now - last_check_time >= cooldown_ms_) {
          last_check_time = now;
          return true;
        }
      }
    }

    return false;
  }

  void KeyState::KeyDown(const std::uint32_t vk_key, ModifierKey) {
    SetKeyState(vk_key, true);
  }

  void KeyState::KeyUp(const std::uint32_t vk_key, ModifierKey) {
    SetKeyState(vk_key, false);
  }

  void KeyState::KeyDown(const SDL_GamepadButton button) {
    SetGamepadButtonState(button, true);
  }

  void KeyState::KeyUp(const SDL_GamepadButton button) {
    SetGamepadButtonState(button, false);
  }

  void KeyState::SetGamepadButtonState(const SDL_GamepadButton button, const bool is_down) {
    common::concurrency::ScopedSpinlock lock(spinlock_);

    if (is_down) {
      if (!gamepad_buttons_down_.insert(button).second) {
        return; // Already down, so nothing it is part of can have changed.
      }
    } else if (gamepad_buttons_down_.erase(button) == 0) {
      return;
    }

    // A button that is one of several says nothing about the key on its own, so the key follows all of
    // its buttons at once and every binding this button is part of is recomputed.
    for (const auto& [vk_key, gamepad_buttons] : gamepad_bindings_) {
      if (!std::ranges::contains(gamepad_buttons, button)) {
        continue;
      }

      SetKeyStateLocked(vk_key, std::ranges::all_of(gamepad_buttons, [this](const SDL_GamepadButton each) {
        return gamepad_buttons_down_.contains(each);
      }));
    }
  }

  void KeyState::GamepadRemoved() {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    if (gamepad_buttons_down_.empty()) {
      return;
    }

    // Let go of everything it was holding at once, rather than button by button: the button ups are
    // what would normally release them, and they went away with the gamepad. Every key the buttons
    // stand in for follows - a key with no button behind it was never the gamepad's to press.
    gamepad_buttons_down_.clear();
    for (const auto& binding : gamepad_bindings_) {
      SetKeyStateLocked(binding.vk_key, false);
    }
  }

  bool KeyState::IsKeyHeld(const std::uint32_t key_code) const {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    const auto it = key_registry_.find(key_code);
    return it != key_registry_.end() && it->second.is_down;
  }

  void KeyState::SetKeyState(const std::uint32_t key_code, const bool is_down) {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    SetKeyStateLocked(key_code, is_down);
  }

  void KeyState::SetKeyStateLocked(const std::uint32_t key_code, const bool is_down) {
    if (const auto it = key_registry_.find(key_code); it != key_registry_.end()) {
      if (auto& [key_is_down, was_pressed, _] = it->second; key_is_down != is_down) {
        key_is_down = is_down;
        // Only the press itself is a press: a repeat while the key is already down is the same one, and
        // letting go must not consume a press the caller has not been told about yet.
        was_pressed |= is_down;
      }
    }
  }

  std::vector<std::uint32_t> KeyState::GetRegisteredKeys() const {
    std::vector<std::uint32_t> keys;
    common::concurrency::ScopedSpinlock lock(spinlock_);
    for (const auto& key : key_registry_ | std::views::keys) {
      keys.push_back(key);
    }

    return keys;
  }
}
