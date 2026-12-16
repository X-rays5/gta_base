//
// Created by X-ray on 01/06/2025.
//

#ifndef KEY_STATE_HPP_06162834
#define KEY_STATE_HPP_06162834
#include <chrono>
#include <vector>
#include <ankerl/unordered_dense.h>
#include "key_event_listener.hpp"

namespace base::menu::util {
  /**
   * A class that registers the state of a set of keys and provides methods to check if a key was pressed or is currently down.
   */
  class KeyState final : public KeyEventListener {
  public:
    struct KeyStateData {
      bool is_down = false;
      bool was_pressed = false;
      std::chrono::steady_clock::time_point last_check_time{};
    };

    /**
     * A virtual key this state tracks, and the gamepad buttons standing in for it, if any.
     *
     * A button keeps no state of its own, it drives the key's: a caller asks about the key and never
     * has to know which input the player used to press it. More than one button is a chord, and the
     * key is down only while every one of them is - which is what leaves a single button of it doing
     * whatever the game does with that button.
     */
    struct KeyBinding {
      std::uint32_t vk_key{};
      std::vector<SDL_GamepadButton> gamepad_buttons;

      KeyBinding() = default;
      /// Implicit, so a key with no button standing in for it is written as the bare key code.
      KeyBinding(const std::uint32_t vk_key) : vk_key(vk_key) {}
      KeyBinding(const std::uint32_t vk_key, const SDL_GamepadButton gamepad_button) : vk_key(vk_key), gamepad_buttons{gamepad_button} {}
      /// Several at once, which is a chord: all of them have to be down for the key to be.
      KeyBinding(const std::uint32_t vk_key, const std::vector<SDL_GamepadButton>& gamepad_buttons) : vk_key(vk_key), gamepad_buttons(gamepad_buttons) {}
    };

  public:
    /**
     * @param bindings The keys to track, each with the gamepad buttons that stand in for it, if any.
     * @param cooldown_ms
     */
    KeyState(const std::vector<KeyBinding>& bindings, std::chrono::milliseconds cooldown_ms);
    ~KeyState() override;

    /**
     * Checks if a key was pressed since the last check and the cooldown period has passed.
     * @param key_code Virtual key code of the key to check.
     * @return True if the key was pressed since the last check, and the cooldown period has passed.
     */
    bool WasKeyPressed(std::uint32_t key_code);

    /**
     * Checks if a key is currently down and the cooldown period has passed.
     * @param key_code Virtual key code of the key to check.
     * @return True if a key is currently down and the cooldown period has passed.
     */
    bool IsKeyDown(std::uint32_t key_code);

    /**
     * Checks if a key is down right now, whichever input put it there.
     *
     * A read rather than a check the way IsKeyDown is: nothing is consumed and the cooldown is not
     * consulted, so it can be asked every frame for as long as the answer has to keep being true -
     * which is what a caller holding the game off the buttons of a chord does.
     * @param key_code Virtual key code of the key to check.
     * @return True if the key is down.
     */
    [[nodiscard]] bool IsKeyHeld(std::uint32_t key_code) const;

    /**
     * Checks if the specified key is currently down and the cooldown period has passed.
     * @param vk_key Virtual key code of the key to check.
     * @param modifier Modifier key that was pressed along with the key, if any.
     */
    virtual void KeyDown(std::uint32_t vk_key, ModifierKey modifier) override;

    /**
     * Presses the key or keys the button stands in for, when it stands in for any - a key several
     * buttons stand in for is pressed only once they all are. A button bound by nothing this state
     * tracks is not this state's to record.
     * @param button SDL_GamepadButton enum value of the button that was pressed.
     */
    virtual void KeyDown(SDL_GamepadButton button) override;

    /**
     * Checks if the specified key was released, and the cooldown period has passed.
     * @param vk_key Virtual key code of the key to check.
     * @param modifier Modifier key that was pressed along with the key, if any.
     */
    virtual void KeyUp(std::uint32_t vk_key, ModifierKey modifier) override;

    /**
     * Releases the key the button stands in for, when it stands in for one.
     * @param button SDL_GamepadButton enum value of the button that was released.
     */
    virtual void KeyUp(SDL_GamepadButton button) override;

    /**
     * Releases everything the gamepad was holding, which is what saves a button it was holding when it
     * was unplugged from staying down - and, for a chord, from leaving the menu opening on one of its
     * buttons.
     */
    virtual void GamepadRemoved() override;

    /**
     * Returns a vector containing the virtual key codes of all registered keys.
     * @return A vector containing the virtual key codes of all registered keys.
     */
    std::vector<std::uint32_t> GetRegisteredKeys() const;

  private:
    void SetKeyState(std::uint32_t key_code, bool is_down);

    /// Sets a key's state. Call with spinlock_ held.
    void SetKeyStateLocked(std::uint32_t key_code, bool is_down);

    /// Records a button as down or up and makes the keys it is part of follow it, which for a chord
    /// means recomputing them: a button on its own says nothing about a key it shares with others.
    void SetGamepadButtonState(SDL_GamepadButton button, bool is_down);

    mutable common::concurrency::Spinlock spinlock_;
    std::size_t key_event_handler_id_{};
    std::chrono::milliseconds cooldown_ms_{};
    ankerl::unordered_dense::map<std::uint32_t, KeyStateData> key_registry_;
    /// The bindings that name buttons. A button that arrives is looked up among these, and one no
    /// binding here names is not this state's to record.
    std::vector<KeyBinding> gamepad_bindings_;
    /// The buttons held right now, which is what makes a chord's key down only while all of it is.
    ankerl::unordered_dense::set<SDL_GamepadButton> gamepad_buttons_down_;
  };
}

#endif //KEY_STATE_HPP_06162834
