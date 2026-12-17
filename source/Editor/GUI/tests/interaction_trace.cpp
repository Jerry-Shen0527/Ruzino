#include "RHI/interaction_trace.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <thread>

#include "GUI/window.h"
#include "RHI/DeviceManager/DeviceManager.h"
#include "RHI/rhi.hpp"
#include "imgui.h"

using namespace Ruzino;

TEST(InteractionTrace, RecordsFramesAndCommandsWithoutText)
{
#ifdef __linux__
    if (!std::getenv("DISPLAY"))
        GTEST_SKIP();
#endif
    Window window;
    EXPECT_FALSE(ui_trace::enabled());
    auto path = ui_trace::start("test_output/interaction_trace_test");
    ASSERT_FALSE(path.empty());
    std::thread worker([] { ui_trace::emit("worker", "one\ttwo\nthree"); });
    worker.join();
    auto* manager = RHI::internal::get_device_manager();
    window.register_function_after_frame([&, count = 0](Window*) mutable {
        if (++count == 1) {
            auto& io = ImGui::GetIO();
            io.WantTextInput = true;
            manager->KeyboardUpdate(GLFW_KEY_A, 0, GLFW_PRESS, 0);
            manager->KeyboardUpdate(GLFW_KEY_A, 0, GLFW_RELEASE, 0);
            io.WantTextInput = false;
            manager->KeyboardUpdate(GLFW_KEY_W, 0, GLFW_PRESS, 0);
            manager->KeyboardUpdate(GLFW_KEY_W, 0, GLFW_RELEASE, 0);
            manager->MouseButtonUpdate(0, GLFW_PRESS, 0);
            manager->MouseButtonUpdate(0, GLFW_RELEASE, 0);
        }
        else {
            window.close();
        }
    });
    window.run();
    ui_trace::stop();
    EXPECT_FALSE(ui_trace::enabled());
    ui_trace::emit("after.stop");
    std::ifstream file(path);
    ASSERT_TRUE(file);
    std::string log((std::istreambuf_iterator<char>(file)), {});
    EXPECT_NE(log.find("one two three"), std::string::npos);
    EXPECT_NE(log.find("\t1\tframe\t"), std::string::npos);
    EXPECT_NE(log.find("down key=W"), std::string::npos);
    EXPECT_NE(log.find("input.mouse"), std::string::npos);
    EXPECT_EQ(log.find("key=A"), std::string::npos);
    EXPECT_NE(log.find("dropped=0"), std::string::npos);
    EXPECT_EQ(log.find("after.stop"), std::string::npos);
}
