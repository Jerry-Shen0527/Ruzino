#include "../source/frame_resources.hpp"

#include <gtest/gtest.h>

using Ruzino::FrameResources;

TEST(FrameResources, FanOutAndAliasedPassThrough)
{
    FrameResources<int> frame;
    frame.compile(5, 2);
    frame.read(0, 1, false);
    frame.read(0, 2, false);
    frame.read(1, 4, false);
    int handle = 1;
    std::vector<int> released;
    auto release = [&](int value) { released.push_back(value); };
    frame.schedule(0, &handle, 1);
    frame.retire(1, release);
    frame.schedule(1, &handle, 1);
    frame.retire(2, release);
    EXPECT_TRUE(released.empty());
    frame.retire(4, release);
    frame.finish(release);
    EXPECT_EQ(released, std::vector<int>{ 1 });
}

TEST(FrameResources, ExportHistoryAndAbortedFrame)
{
    FrameResources<int> frame;
    frame.compile(3, 3);
    frame.read(0, 1, true);
    frame.read(0, 2, false);
    frame.read(1, 2, false);
    int a, b, c;
    std::vector<int> released;
    auto release = [&](int value) { released.push_back(value); };
    frame.schedule(0, &a, 1);
    frame.schedule(1, &b, 2);
    frame.schedule(2, &c, 3);
    frame.pin(&b, 2);
    frame.retire(2, release);
    EXPECT_TRUE(released.empty());
    frame.transfer_to_history(&b);
    frame.finish(release);
    frame.finish(release);
    std::sort(released.begin(), released.end());
    EXPECT_EQ(released, (std::vector<int>{ 1, 3 }));
    frame.schedule(1, &a, 4);
    frame.finish(release);
    EXPECT_EQ(released.back(), 4);
}
