#pragma once

// Minimal string-keyed broadcast event bus (signal/slot).
//
// Extracted from GUI's WindowEventSystem so non-GUI modules (Stage, tests,
// headless tools) can own their own bus instances; `Window::events()` and
// `Stage::events()` are independent instances of this class. Callbacks fire
// synchronously, in subscription order, on the emitting thread.
//
// Deliberate limitations (fine for the current single-threaded owners):
// - Use a scoped subscription when a listener can be destroyed before its
//   bus. Retain the returned token for as long as the listener is active.
// - Calling subscribe() from inside a callback of the SAME event mutates
//   the vector being iterated and is undefined behavior.

#include <any>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Header-only: no export macro needed. Guard the namespace macros the same
// way every module's api.h does, so this header stands alone.
#ifndef RUZINO_NAMESPACE_OPEN_SCOPE
#define RUZINO_NAMESPACE_OPEN_SCOPE  namespace Ruzino {
#define RUZINO_NAMESPACE_CLOSE_SCOPE }
#endif

RUZINO_NAMESPACE_OPEN_SCOPE

class EventBus {
   public:
    using EventCallback = std::function<void(const std::string& event_data)>;
    using EventCallbackAny = std::function<void(const std::any& event_data)>;

    class Subscription {
       public:
        Subscription() = default;
        Subscription(Subscription&&) noexcept = default;
        Subscription& operator=(Subscription&&) noexcept = default;

        explicit operator bool() const
        {
            return bool(callback_);
        }

       private:
        friend class EventBus;
        explicit Subscription(std::shared_ptr<void> callback)
            : callback_(std::move(callback))
        {
        }

        std::shared_ptr<void> callback_;
    };

    void subscribe(const std::string& event_name, EventCallback callback)
    {
        subscribers_[event_name].push_back(std::move(callback));
    }

    void subscribe_any(const std::string& event_name, EventCallbackAny callback)
    {
        subscribers_any_[event_name].push_back(std::move(callback));
    }

    [[nodiscard]] Subscription subscribe_scoped(
        const std::string& event_name,
        EventCallback callback)
    {
        return add_scoped(subscribers_[event_name], std::move(callback));
    }

    [[nodiscard]] Subscription subscribe_any_scoped(
        const std::string& event_name,
        EventCallbackAny callback)
    {
        return add_scoped(subscribers_any_[event_name], std::move(callback));
    }

    void emit(const std::string& event_name, const std::string& event_data = "")
    {
        auto it = subscribers_.find(event_name);
        if (it != subscribers_.end()) {
            for (auto& callback : it->second) {
                callback(event_data);
            }
        }
    }

    void emit_any(const std::string& event_name, const std::any& event_data)
    {
        auto it = subscribers_any_.find(event_name);
        if (it != subscribers_any_.end()) {
            for (auto& callback : it->second) {
                callback(event_data);
            }
        }
    }

   private:
    template<typename Callback>
    struct ScopedHandler {
        std::weak_ptr<Callback> callback;

        void operator()(const auto& data) const
        {
            if (auto listener = callback.lock()) {
                (*listener)(data);
            }
        }
    };

    template<typename Callback>
    static Subscription add_scoped(
        std::vector<Callback>& callbacks,
        Callback callback)
    {
        std::erase_if(callbacks, [](const Callback& existing) {
            const auto* handler =
                existing.template target<ScopedHandler<Callback>>();
            return handler && handler->callback.expired();
        });
        auto listener = std::make_shared<Callback>(std::move(callback));
        callbacks.emplace_back(ScopedHandler<Callback>{ listener });
        return Subscription(std::move(listener));
    }

    std::unordered_map<std::string, std::vector<EventCallback>> subscribers_;
    std::unordered_map<std::string, std::vector<EventCallbackAny>>
        subscribers_any_;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
