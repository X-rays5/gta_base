//
// Created by X-ray on 18/09/2026.
//

#pragma once
#include <ankerl/unordered_dense.h>
#include <base-common/concurrency/spinlock.hpp>
#include <SDL3/SDL_events.h>

namespace base::menu::sdl {
  class SDLEventListener {
  public:
    virtual ~SDLEventListener() = default;

    virtual void HandleSDLEvent(const SDL_Event& event) = 0;
  };

  /**
   * Turns SDL's gamepad events into calls on the handlers registered here.
   *
   * SDL is initialized, pumped and quit on this class's own thread and nowhere else: SDL only lets
   * events be pumped from the thread that initialized it, so the two cannot be separated. The handlers
   * are still called away from that thread, on the pool.
   */
  class SDLEventManager {
  private:
    class HandlerBase {
    public:
      virtual ~HandlerBase() = default;
      virtual void Call(const SDL_Event& event) = 0;
    };

    template <typename Handler>
    class ConcreteHandler : public HandlerBase {
    private:
      Handler handler_;

    public:
      explicit ConcreteHandler(const Handler& handler) : handler_(handler) {}

      virtual void Call(const SDL_Event& event) override {
        // Handle different types of handlers
        if constexpr (std::is_pointer_v<Handler> && std::is_base_of_v<SDLEventListener, std::remove_pointer_t<Handler>>) {
          // It's an SDLEventListener pointer
          handler_->HandleSDLEvent(event);
        } else {
          // It's a function pointer or a callable object (functor, lambda, etc.)
          handler_(event);
        }
      }
    };

  public:
    SDLEventManager();
    ~SDLEventManager();

    template <typename Handler>
    std::size_t AddSDLEventHandler(Handler&& handler) {
      common::concurrency::ScopedSpinlock lock(spinlock_);
      const std::size_t id = next_event_handler_id_.fetch_add(1);
      sdl_event_handlers_[id] = std::make_unique<ConcreteHandler<Handler>>(std::forward<Handler>(handler));

      LOG_DEBUG("Added SDL event handler with id: {}", id);
      return id;
    }

    std::size_t AddSDLEventHandler(SDLEventListener* listener) {
      struct ListenerCallable {
        SDLEventListener* listener;

        void operator()(const SDL_Event& event) const {
          listener->HandleSDLEvent(event);
        }
      };

      // Call the template overload with the callable wrapper
      return AddSDLEventHandler(ListenerCallable{listener});
    }

    void RemoveSDLEventHandler(const std::size_t id) {
      common::concurrency::ScopedSpinlock lock(spinlock_);
      sdl_event_handlers_.erase(id);
    }

  private:
    static void PollEvents();
    void DispatchEvent(const SDL_Event& event);

    common::concurrency::Spinlock spinlock_;
    // Non-owning: a handler must outlive its registration, or be removed before it dies
    ankerl::unordered_dense::map<std::size_t, std::unique_ptr<HandlerBase>> sdl_event_handlers_;
    std::atomic<std::size_t> next_event_handler_id_ = 0;
    /// Owns SDL itself: it initializes it, pumps it and quits it.
    std::thread sdl_thread_;
  };

  inline SDLEventManager* kSDL_EVENT_MANAGER = nullptr;
}
