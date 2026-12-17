#include "RHI/interaction_trace.hpp"

#include <spdlog/async_logger.h>
#include <spdlog/details/os.h>
#include <spdlog/details/thread_pool.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>

namespace Ruzino::ui_trace {
namespace {
    std::atomic<bool> active{ false };
    std::atomic<uint64_t> frame{ 0 };
    std::mutex gate;
    Clock::time_point origin;
    // Private queue. Never change the application's default logger, sinks or
    // level.
    std::shared_ptr<spdlog::details::thread_pool> queue;
    std::shared_ptr<spdlog::async_logger> logger;
}  // namespace

bool enabled() noexcept
{
    return active.load(std::memory_order_relaxed);
}

void begin_frame() noexcept
{
    if (enabled())
        ++frame;
}

std::string start(const char* directory) noexcept
{
    if (enabled())
        return {};
    try {
        using namespace std::chrono;
        auto stamp =
            duration_cast<microseconds>(system_clock::now().time_since_epoch())
                .count();
        auto path = std::filesystem::absolute(
            std::filesystem::path(directory) /
            fmt::format("ui-{}-{}.log", stamp, spdlog::details::os::pid()));
        std::filesystem::create_directories(path.parent_path());
        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(
            path.string(), false);
        auto pool = std::make_shared<spdlog::details::thread_pool>(8192, 1);
        auto writer = std::make_shared<spdlog::async_logger>(
            "ui_trace",
            sink,
            pool,
            spdlog::async_overflow_policy::overrun_oldest);
        // Thread ID is captured on the producer. Flush on the writer thread
        // so the last input is readable even while the UI is blocked.
        writer->set_pattern("%v");
        writer->flush_on(spdlog::level::info);
        writer->info("end_us\tframe\tevent\tduration_us\tdetail\tthread");
        {
            std::lock_guard lock(gate);
            queue = std::move(pool);
            logger = std::move(writer);
            origin = Clock::now();
            frame = 0;
            active = true;
        }
        RZ_UI_EVENT("session.start", "unix_us={} threshold_us=1000", stamp);
        spdlog::info("UI trace enabled: {}", path.string());
        return path.string();
    }
    catch (const std::exception& e) {
        spdlog::error("Failed to open UI trace: {}", e.what());
        return {};
    }
}

void emit(
    std::string_view event,
    std::string_view detail,
    int64_t duration_us) noexcept
{
    if (!enabled())
        return;
    try {
        std::string text(detail.substr(0, 1024));
        for (char& c : text)
            if (c == '\t' || c == '\n' || c == '\r')
                c = ' ';
        std::lock_guard lock(gate);
        if (!logger)
            return;
        auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                      Clock::now() - origin)
                      .count();
        logger->info(
            "{}\t{}\t{}\t{}\t{}\t{}",
            us,
            frame.load(),
            event,
            duration_us,
            text,
            spdlog::details::os::thread_id());
    }
    catch (...) {
        // Diagnostics must not fail a graph execution or a UI callback.
    }
}

void stop() noexcept
{
    if (!enabled())
        return;
    RZ_UI_EVENT("session.stop", "dropped={}", queue->overrun_counter());
    active = false;
    {
        std::lock_guard lock(gate);
        logger.reset();
    }
    // Joins the worker after draining pending messages. Do this before DLL
    // teardown, never in a static destructor under the Windows loader lock.
    queue.reset();
    spdlog::info("UI trace stopped");
}
}  // namespace Ruzino::ui_trace
