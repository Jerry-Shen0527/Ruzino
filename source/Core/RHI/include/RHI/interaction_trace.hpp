#pragma once

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "api.h"

// One clock, frame counter and sink shared by the editor and render plugins.
// Start/stop on the UI thread. Workers can emit events without touching ImGui.
namespace Ruzino::ui_trace {
using Clock = std::chrono::steady_clock;

RHI_API bool enabled() noexcept;
RHI_API std::string start(
    const char* directory = "test_output/ui_trace") noexcept;
RHI_API void stop() noexcept;
RHI_API void begin_frame() noexcept;
RHI_API void emit(
    std::string_view event,
    std::string_view detail = {},
    int64_t duration_us = 0) noexcept;

class Scope {
   public:
    // Names and details must outlive the scope. Times are inclusive CPU wall
    // times, including any waits already present in the application.
    Scope(
        const char* event,
        int64_t threshold_us = 1000,
        const char* detail = "") noexcept
        : event_(enabled() ? event : nullptr),
          threshold_(threshold_us),
          detail_(detail),
          start_(event_ ? Clock::now() : Clock::time_point{})
    {
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope()
    {
        if (!event_)
            return;
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                           Clock::now() - start_)
                           .count();
        if (elapsed >= threshold_)
            emit(event_, detail_, elapsed);
    }

   private:
    const char* event_;
    int64_t threshold_;
    const char* detail_;
    Clock::time_point start_;
};
}  // namespace Ruzino::ui_trace

// Do not evaluate paths, labels or formatting arguments when tracing is off.
#define RZ_UI_EVENT(event, ...)                                            \
    do {                                                                   \
        if (::Ruzino::ui_trace::enabled()) {                               \
            try {                                                          \
                ::Ruzino::ui_trace::emit(event, fmt::format(__VA_ARGS__)); \
            }                                                              \
            catch (...) {                                                  \
            }                                                              \
        }                                                                  \
    } while (false)
