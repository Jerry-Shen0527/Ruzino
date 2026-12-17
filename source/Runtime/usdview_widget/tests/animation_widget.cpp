#include "widgets/animation/animation_widget.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "GUI/window.h"
#include "imgui_internal.h"
#include "pxr/base/gf/math.h"
#include "pxr/base/gf/rotation.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "stage/stage.hpp"
#include "widgets/animation/animation_keys.h"
#include "widgets/usdtree/usd_fileviewer.h"

#ifdef __linux__
#include <cstdlib>
#endif

using namespace Ruzino;

namespace {

pxr::UsdAttribute transform_attr(Stage* stage, const pxr::SdfPath& path)
{
    auto prim = stage->get_usd_stage()->GetPrimAtPath(path);
    pxr::UsdGeomXformable xformable(prim);
    bool resets = false;
    auto ops = xformable.GetOrderedXformOps(&resets);
    if (ops.empty())
        return pxr::UsdAttribute();  // not keyed yet, no op authored
    return ops[0].GetAttr();
}

std::vector<double> sample_times(Stage* stage, const pxr::SdfPath& path)
{
    std::vector<double> times;
    auto attr = transform_attr(stage, path);
    if (attr)
        attr.GetTimeSamples(&times);
    return times;
}

}  // namespace

TEST(AnimationKeys, InsertMoveDeleteKey)
{
    // Stage() opens an existing file; wipe leftovers so every run starts
    // from the same empty stage.
    std::error_code ec;
    std::filesystem::remove("test_animation_keys.usdc", ec);

    auto stage = create_global_stage("test_animation_keys.usdc");
    // create_prim appends a unique child, so key the prim it actually made.
    const pxr::SdfPath sphere =
        stage->create_sphere(pxr::SdfPath("/sphere")).GetPrim().GetPath();
    ASSERT_TRUE(stage->get_usd_stage()->GetPrimAtPath(sphere));

    double tps = animation_keys::GetTimeCodesPerSecond(stage.get());
    ASSERT_GT(tps, 0.0);

    // Frame snapping rounds to the nearest frame boundary.
    EXPECT_NEAR(
        animation_keys::SnapToFrame(stage.get(), 6.4 / tps) * tps, 6.0, 1e-6);

    // Initially the sphere is not animated (InsertTransformKey creates the
    // matrix op on first use).
    EXPECT_FALSE(animation_keys::PrimHasTransformKeys(stage.get(), sphere));
    EXPECT_TRUE(sample_times(stage.get(), sphere).empty());

    // Insert three keys at frames 0 / 12 / 24.
    for (double frame : { 0.0, 12.0, 24.0 }) {
        EXPECT_TRUE(
            animation_keys::InsertTransformKey(
                stage.get(), sphere, pxr::UsdTimeCode(frame / tps)));
    }
    EXPECT_TRUE(animation_keys::PrimHasTransformKeys(stage.get(), sphere));

    auto times = sample_times(stage.get(), sphere);
    ASSERT_EQ(times.size(), 3u);
    EXPECT_NEAR(times[0], 0.0, 1e-9);
    EXPECT_NEAR(times[1], 12.0 / tps, 1e-9);
    EXPECT_NEAR(times[2], 24.0 / tps, 1e-9);

    // The keyed-prims scan finds the sphere with one channel per decomposed
    // op (Translate / Orient / Scale), each carrying the three keys.
    auto keyed = animation_keys::GetKeyedPrims(stage.get());
    ASSERT_EQ(keyed.size(), 1u);
    EXPECT_EQ(keyed[0].path, sphere);
    ASSERT_EQ(keyed[0].attributes.size(), 3u);
    std::set<std::string> channel_names;
    for (auto& channel : keyed[0].attributes) {
        channel_names.insert(channel.display_name);
        EXPECT_EQ(channel.times.size(), 3u);
    }
    EXPECT_TRUE(channel_names.count("Translate"));
    EXPECT_TRUE(channel_names.count("Orient"));
    EXPECT_TRUE(channel_names.count("Scale"));
    EXPECT_EQ(keyed[0].summary_times.size(), 3u);

    // Move the middle key from frame 12 to frame 6.
    EXPECT_TRUE(
        animation_keys::MoveKey(
            stage.get(),
            transform_attr(stage.get(), sphere),
            12.0 / tps,
            6.0 / tps));
    times = sample_times(stage.get(), sphere);
    ASSERT_EQ(times.size(), 3u);
    EXPECT_NEAR(times[1], 6.0 / tps, 1e-9);

    // Deleting at a time with no key nearby does nothing.
    EXPECT_FALSE(
        animation_keys::DeleteKeyAt(
            stage.get(),
            transform_attr(stage.get(), sphere),
            pxr::UsdTimeCode(20.0 / tps)));
    EXPECT_EQ(sample_times(stage.get(), sphere).size(), 3u);

    // Delete the key at frame 6.
    EXPECT_TRUE(
        animation_keys::DeleteKeyAt(
            stage.get(),
            transform_attr(stage.get(), sphere),
            pxr::UsdTimeCode(6.0 / tps)));
    times = sample_times(stage.get(), sphere);
    ASSERT_EQ(times.size(), 2u);
    EXPECT_NEAR(times[0], 0.0, 1e-9);
    EXPECT_NEAR(times[1], 24.0 / tps, 1e-9);
}

TEST(AnimationKeys, DecomposedKeysSlerpRotation)
{
    std::error_code ec;
    std::filesystem::remove("test_anim_slerp.usdc", ec);
    auto stage = create_global_stage("test_anim_slerp.usdc");
    const pxr::SdfPath sphere =
        stage->create_sphere(pxr::SdfPath("/sphere")).GetPrim().GetPath();
    pxr::UsdGeomXformable xformable(
        stage->get_usd_stage()->GetPrimAtPath(sphere));

    // Two keys: identity, then a 180-degree yaw about Z. A matrix op would
    // element-lerp these into a singular matrix at the midpoint; the
    // decomposed stack slerps the orient instead.
    pxr::GfMatrix4d k0(1.0);
    pxr::GfMatrix4d k1(1.0);
    k1.SetRotate(pxr::GfRotation(pxr::GfVec3d(0, 0, 1), 180.0));
    ASSERT_TRUE(
        animation_keys::AuthorLocalTransform(
            xformable, k0, pxr::UsdTimeCode(0.0)));
    ASSERT_TRUE(
        animation_keys::AuthorLocalTransform(
            xformable, k1, pxr::UsdTimeCode(1.0)));

    // The stack is the canonical decomposed triple, each channel keyed.
    bool resets = false;
    auto ops = xformable.GetOrderedXformOps(&resets);
    ASSERT_EQ(ops.size(), 3u);
    EXPECT_EQ(ops[0].GetOpType(), pxr::UsdGeomXformOp::TypeTranslate);
    EXPECT_EQ(ops[1].GetOpType(), pxr::UsdGeomXformOp::TypeOrient);
    EXPECT_EQ(ops[2].GetOpType(), pxr::UsdGeomXformOp::TypeScale);
    for (auto& op : ops) {
        std::vector<double> ts;
        op.GetAttr().GetTimeSamples(&ts);
        ASSERT_EQ(ts.size(), 2u);
    }

    // Midpoint composes a clean 90-degree yaw: the basis stays unit-length
    // and perpendicular to the start (with matrix lerp the X row would be
    // the zero vector and the determinant would collapse to 0).
    pxr::GfMatrix4d mid(1.0);
    ASSERT_TRUE(
        animation_keys::GetLocalTransform(
            xformable, &mid, pxr::UsdTimeCode(0.5)));
    pxr::GfVec3d x_axis = mid.TransformDir(pxr::GfVec3d(1, 0, 0));
    EXPECT_NEAR(x_axis.GetLength(), 1.0, 1e-4);
    EXPECT_NEAR(GfDot(x_axis, pxr::GfVec3d(1, 0, 0)), 0.0, 1e-4);
    EXPECT_NEAR(mid.GetDeterminant3(), 1.0, 1e-3);
}

TEST(AnimationKeys, LegacyMatrixOpMigrates)
{
    std::error_code ec;
    std::filesystem::remove("test_anim_migrate.usdc", ec);
    auto stage = create_global_stage("test_anim_migrate.usdc");
    const pxr::SdfPath sphere =
        stage->create_sphere(pxr::SdfPath("/sphere")).GetPrim().GetPath();
    pxr::UsdGeomXformable xformable(
        stage->get_usd_stage()->GetPrimAtPath(sphere));

    // Author the legacy way: a single xformOp:transform with two samples.
    auto matrix_op = xformable.AddTransformOp();
    xformable.SetXformOpOrder({ matrix_op });
    pxr::GfMatrix4d a(1.0);
    a.SetTranslate(pxr::GfVec3d(1, 2, 3));
    pxr::GfMatrix4d b(1.0);
    b.SetRotate(pxr::GfRotation(pxr::GfVec3d(0, 0, 1), 90.0));
    b.SetTranslateOnly(pxr::GfVec3d(4, 5, 6));
    matrix_op.Set(a, pxr::UsdTimeCode(0.0));
    matrix_op.Set(b, pxr::UsdTimeCode(1.0));

    auto ops = animation_keys::EnsureDecomposedStack(xformable);
    ASSERT_TRUE(ops.valid());

    // The matrix op no longer animates; the three channels carry the keys.
    EXPECT_EQ(matrix_op.GetAttr().GetNumTimeSamples(), 0u);
    for (auto* op : { &ops.translate, &ops.orient, &ops.scale }) {
        std::vector<double> ts;
        op->GetAttr().GetTimeSamples(&ts);
        ASSERT_EQ(ts.size(), 2u);
    }

    // The composed values survive the migration at both sample times.
    pxr::GfMatrix4d out(1.0);
    ASSERT_TRUE(
        animation_keys::GetLocalTransform(
            xformable, &out, pxr::UsdTimeCode(0.0)));
    EXPECT_NEAR(out.ExtractTranslation()[0], 1.0, 1e-9);
    EXPECT_NEAR(out.ExtractTranslation()[2], 3.0, 1e-9);

    ASSERT_TRUE(
        animation_keys::GetLocalTransform(
            xformable, &out, pxr::UsdTimeCode(1.0)));
    EXPECT_NEAR(out.ExtractTranslation()[1], 5.0, 1e-9);
    pxr::GfVec3d x_axis = out.TransformDir(pxr::GfVec3d(1, 0, 0));
    EXPECT_NEAR(GfDot(x_axis, pxr::GfVec3d(1, 0, 0)), 0.0, 1e-4);
}

TEST(AnimationWidget, DragFrameRangeCommitsOnRelease)
{
    const auto output =
        std::filesystem::path("test_output") / "animation_widget";
    std::filesystem::create_directories(output);
    auto stage = create_global_stage((output / "frame_range.usda").string());
    stage->save_on_destruct = false;
    animation_keys::SetFrameRange(stage.get(), 10.0, 200.0);
    AnimationWidget widget(stage.get(), std::make_shared<StagePanelsState>());

    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)>
        context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(900, 600);
    io.Fonts->AddFontDefault();
    io.Fonts->Build();

    const auto frame = [&](bool open_options = false) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(20, 20));
        ImGui::SetNextWindowSize(ImVec2(800, 500));
        ImGui::Begin("Animation range test");
        if (open_options) {
            ImGui::OpenPopup("animation_options");
        }
        widget.BuildUI();
        ImGui::End();
        ImGui::Render();
    };

    frame(true);
    frame();
    ASSERT_FALSE(context->OpenPopupStack.empty());
    const auto* popup = context->OpenPopupStack.back().Window;
    ASSERT_NE(popup, nullptr);
    const auto origin = popup->DC.CursorStartPos;
    const ImVec2 start_drag(
        origin.x + 16.0f, origin.y + ImGui::GetFrameHeight() * 0.5f);

    io.AddMousePosEvent(start_drag.x, start_drag.y);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMousePosEvent(start_drag.x + 30.0f, start_drag.y);
    frame();
    EXPECT_NEAR(animation_keys::GetFrameRange(stage.get()).first, 10.0, 1e-9);

    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    const auto range = animation_keys::GetFrameRange(stage.get());
    EXPECT_GT(range.first, 10.0);
    EXPECT_NEAR(range.second, 200.0, 1e-9);
}

TEST(AnimationWidget, CreateWidgetSmoke)
{
#ifdef __linux__
    const char* display = std::getenv("DISPLAY");
    if (!display || std::string(display).empty()) {
        GTEST_SKIP() << "Skipping: no DISPLAY available (headless environment)";
    }
#endif
    std::error_code ec;
    std::filesystem::remove("test_animation_widget.usdc", ec);
    auto stage = create_global_stage("test_animation_widget.usdc");
    const pxr::SdfPath sphere =
        stage->create_sphere(pxr::SdfPath("/sphere")).GetPrim().GetPath();

    // Two keys so the dope sheet has a connected pair of diamonds to draw.
    double tps = animation_keys::GetTimeCodesPerSecond(stage.get());
    animation_keys::InsertTransformKey(
        stage.get(), sphere, pxr::UsdTimeCode(0.0));
    animation_keys::InsertTransformKey(
        stage.get(), sphere, pxr::UsdTimeCode(24.0 / tps));

    auto panels_state = std::make_shared<StagePanelsState>();
    auto window = std::make_unique<Window>();
    window->register_widget(
        std::make_unique<StageViewerWidget>(stage.get(), panels_state));
    window->register_widget(
        std::make_unique<AnimationWidget>(stage.get(), panels_state));
    window->register_function_after_frame([](Window* window) {
        static int frame_count = 0;
        frame_count++;
        if (frame_count > 100) {
            window->close();
        }
    });
    window->run();
    window.reset();
}
