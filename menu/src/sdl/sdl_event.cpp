//
// Created by X-ray on 18/09/2026.
//

#include "sdl_event.hpp"

#include <SDL3/SDL.h>
#include "../util/thread_pool.hpp"

namespace base::menu::sdl {
  SDLEventManager::SDLEventManager() {
    if (kSDL_EVENT_MANAGER) {
      throw std::runtime_error("SDLEventManager instance already exists");
    }

    kSDL_EVENT_MANAGER = this;

    // All of SDL happens on this thread: it is the one that initialized it, and the only one SDL will
    // take an event poll from.
    sdl_thread_ = std::thread([] {
      if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        LOG_ERROR("Failed to initialize SDL: {}", SDL_GetError());
        return;
      }

      while (globals::kRUNNING) {
        PollEvents();
        std::this_thread::yield();
      }

      SDL_Quit();
    });
  }

  SDLEventManager::~SDLEventManager() {
    if (sdl_thread_.joinable()) {
      sdl_thread_.join();
    }

    kSDL_EVENT_MANAGER = nullptr;
  }

  void SDLEventManager::PollEvents() {
    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
      if (kSDL_EVENT_MANAGER) {
        kSDL_EVENT_MANAGER->DispatchEvent(event);
      }
    }
  }

  void SDLEventManager::DispatchEvent(const SDL_Event& event) {
    common::concurrency::ScopedSpinlock lock(spinlock_);
    for (const auto& handler : sdl_event_handlers_ | std::views::values) {
      if (handler && util::kTHREAD_POOL) {
        util::kTHREAD_POOL->emplace_back([handler = handler.get(), event] {
          handler->Call(event);
        });
      }
    }
  }
}
