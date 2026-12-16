//
// Created by X-ray on 06/05/2023.
//

#include "main.hpp"
#include <memory>
#include <thread>
#include <fmt/args.h>
#include "default.hpp"
#include "as/script/as_script_manager.hpp"
#include "discord/rich_presence.hpp"
#include "hooking/hooking.hpp"
#include "hooking/wndproc.hpp"
#include "hotkey/hotkey_manager.hpp"
#include "memory/pointers.hpp"
#include "natives/invoker.hpp"
#include "options/option_registry.hpp"
#include "render/renderer.hpp"
#include "script/script_manager.hpp"
#include "ui/menu_renderer.hpp"
#include "ui/localization/manager.hpp"
#include "ui/notification/manager.hpp"
#include "ui/script_gui/script_submenu_registry.hpp"
#include "ui/text_input/popup.hpp"
#include "util/startup_shutdown_handler.hpp"
#include "util/thread_pool.hpp"
#include "util/key_input/key_event_listener.hpp"
#include "sdl/sdl_event.hpp"

std::atomic_bool base::menu::globals::kRUNNING = true;

namespace base::menu {
  namespace {
    std::unique_ptr<Default> default_profiles_inst;
    std::unique_ptr<options::OptionRegistry> option_registry_inst;
    std::unique_ptr<hotkey::HotkeyManager> hotkey_manager_inst;
    std::unique_ptr<util::ThreadPool> thread_pool_inst;
    std::unique_ptr<script::ScriptManager> script_manager_inst;
    std::unique_ptr<hooking::WndProc> wndproc_inst;
    std::unique_ptr<sdl::SDLEventManager> sdl_event_manager_inst;
    std::unique_ptr<util::KeyEventWatcher> keywatch_inst;
    std::unique_ptr<memory::Pointers> pointers_inst;
    std::unique_ptr<natives::Invoker> invoker_inst;
    std::unique_ptr<hooking::Manager> hooking_inst;
    std::unique_ptr<ui::localization::Manager> localization_manager_inst;
    std::unique_ptr<discord::RichPresence> discord_rich_presence_inst;
    std::unique_ptr<render::Renderer> render_inst;
    std::unique_ptr<ui::MenuRenderer> menu_renderer_inst;
    std::unique_ptr<ui::notification::Manager> notification_manager_inst;
    std::unique_ptr<ui::text_input::Popup> text_input_popup_inst;
    std::unique_ptr<ui::script_gui::ScriptSubmenuRegistry> script_submenus_inst;
    std::unique_ptr<as::script::ScriptManager> as_script_manager_inst;

    void SetupStartupShutdownSequence(util::StartupShutdownHandler* handler) {
      RegisterThreadPoolStartupShutdown(thread_pool_inst, handler);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "WndProc", wndproc_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "SDLEventManager", sdl_event_manager_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "KeyEventWatcher", keywatch_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "DefaultProfiles", default_profiles_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "OptionRegistry", option_registry_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "HotkeyManager", hotkey_manager_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "ScriptManager", script_manager_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "Pointers", pointers_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "Invoker", invoker_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "HookingManager", hooking_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "LocalizationManager", localization_manager_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "DiscordRichPresence", discord_rich_presence_inst);
      render::Renderer::RendererLifeTime(render_inst, handler);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "MenuRenderer", menu_renderer_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "NotificationManager", notification_manager_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "TextInputPopup", text_input_popup_inst);
      // Before the AngelScript manager, so that it is torn down after it: a page a script made is
      // taken away by that script's own destruction, which means the registry outlives every script
      // that ever registered one. Below the renderer, which every removal reaches.
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "ScriptSubmenus", script_submenus_inst);
      GTA_BASE_DEFAULT_START_DOWN_HANDLER(handler, "AngelScriptManager", as_script_manager_inst);
    }
  }
}

namespace {
  class UnloadKeyWatcher final : public base::menu::hooking::WndProcEventListener {
  public:
    virtual ~UnloadKeyWatcher() override = default;

    virtual void OnWndProc(HWND, const UINT msg, const WPARAM wparam, LPARAM) override {
      if (msg == WM_KEYDOWN && wparam == VK_END) {
        LOG_INFO("Unloading key was pressed...");
        base::menu::globals::kRUNNING = false;
      }
    }
  };
}

DWORD base::menu::menu_main() {
  UnloadKeyWatcher unload_key_watcher;
  auto startup_shutdown_handler = std::make_unique<util::StartupShutdownHandler>();
  SetupStartupShutdownSequence(startup_shutdown_handler.get());

  startup_shutdown_handler->RunInit();

  wndproc_inst->AddWndProcHandler(&unload_key_watcher);

  hooking_inst->Enable();

  LOG_INFO("Loaded");
  while (globals::kRUNNING) {
    std::this_thread::yield();
  }
  LOG_INFO("Unloading...");

  hooking_inst->Disable();

  startup_shutdown_handler.reset();

  return 0;
}
