

#include "widgets/usdtree/usd_fileviewer.h"

#include <gtest/gtest.h>

#include <cmath>

#include "GUI/window.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/usd/sdf/path.h"
#include "pxr/usd/usd/prim.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/sphere.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "stage/hosek_sky.h"
#include "stage/stage.hpp"
#include "widgets/usdview/usdview_widget.hpp"

#ifdef __linux__
#include <cstdlib>
#endif

using namespace Ruzino;

TEST(USDWIDGET, create_widget)
{
#ifdef __linux__
    const char* display = std::getenv("DISPLAY");
    if (!display || std::string(display).empty()) {
        GTEST_SKIP() << "Skipping: no DISPLAY available (headless environment)";
    }
#endif
    auto stage = create_global_stage("test_fileviewer.usdc");

    stage->create_sphere(pxr::SdfPath("/sphere"));

    auto panels_state = std::make_shared<StagePanelsState>();
    auto window = std::make_unique<Window>();
    window->register_widget(
        std::make_unique<StageViewerWidget>(stage.get(), panels_state));
    window->register_widget(
        std::make_unique<InspectorWidget>(stage.get(), panels_state));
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

namespace {

pxr::GfVec3d child_row2(const Stage* stage, const pxr::SdfPath& sky_path)
{
    auto sun = stage->get_usd_stage()->GetPrimAtPath(
        sky_path.AppendChild(pxr::TfToken("Sun")));
    pxr::UsdGeomXformable xform(sun);
    pxr::GfMatrix4d mat =
        xform.ComputeLocalToWorldTransform(pxr::UsdTimeCode::Default());
    auto row = mat.GetRow(2);
    return pxr::GfVec3d(row[0], row[1], row[2]);
}

}  // namespace

TEST(SunPolarMath, KnownValuesAndRoundTrip)
{
    const float s = std::sqrt(0.5f);
    auto d = sun_ui::direction_from_elevation_azimuth(45.0f, 0.0f);
    EXPECT_NEAR(d[0], s, 1e-5);
    EXPECT_NEAR(d[1], s, 1e-5);
    EXPECT_NEAR(d[2], 0.0f, 1e-5);

    d = sun_ui::direction_from_elevation_azimuth(30.0f, 90.0f);
    EXPECT_NEAR(d[0], 0.0f, 1e-5);
    EXPECT_NEAR(d[1], 0.5f, 1e-5);
    EXPECT_NEAR(d[2], std::sqrt(0.75f), 1e-5);

    // The schema fallback direction round-trips through polar form.
    const pxr::GfVec3f fallback(0.5f, 0.7f, 0.5f);
    float elev, azim;
    sun_ui::elevation_azimuth_from_direction(fallback, elev, azim);
    const pxr::GfVec3f back =
        sun_ui::direction_from_elevation_azimuth(elev, azim);
    const float len = fallback.GetLength();
    EXPECT_NEAR(back[0], fallback[0] / len, 1e-5);
    EXPECT_NEAR(back[1], fallback[1] / len, 1e-5);
    EXPECT_NEAR(back[2], fallback[2] / len, 1e-5);
    EXPECT_NEAR(azim, 45.0f, 1e-4);

    // Degenerate input reports zenith instead of NaN-ing.
    sun_ui::elevation_azimuth_from_direction(
        pxr::GfVec3f(0.0f, 0.0f, 0.0f), elev, azim);
    EXPECT_TRUE(std::isfinite(elev));
    EXPECT_TRUE(std::isfinite(azim));
}

TEST(USDWIDGET, create_sky_rig_and_inspector_smoke)
{
#ifdef __linux__
    const char* display = std::getenv("DISPLAY");
    if (!display || std::string(display).empty()) {
        GTEST_SKIP() << "Skipping: no DISPLAY available (headless environment)";
    }
#endif
    auto stage = create_global_stage("test_sky_rig_widget.usdc");

    // The tree-menu action: rig + child sun, then one tick applies the
    // first sync (the sunDirection authoring notice defers to tick).
    auto sky = stage->create_sky_rig(pxr::SdfPath("/"));
    ASSERT_TRUE(sky);
    ASSERT_EQ(sky.GetTypeName(), pxr::TfToken("HosekWilkieSky"));
    ASSERT_TRUE(stage->get_usd_stage()->GetPrimAtPath(
        sky.GetPath().AppendChild(pxr::TfToken("Sun"))));
    stage->tick(1.0f / 60.0f);

    // Self-consistent whatever the stage up axis is: the child light's
    // travel direction (row 2) is exactly away from the reported sun.
    pxr::GfVec3f world_sun;
    ASSERT_TRUE(world_sun_direction(
        stage->get_usd_stage(), sky.GetPath(), world_sun));
    auto row2 = child_row2(stage.get(), sky.GetPath());
    EXPECT_NEAR(row2[0] + world_sun[0], 0.0, 1e-3);
    EXPECT_NEAR(row2[1] + world_sun[1], 0.0, 1e-3);
    EXPECT_NEAR(row2[2] + world_sun[2], 0.0, 1e-3);

    // Inspector smoke with the sky selected: exercises the polar sun
    // control, the shader_path combo and the doc tooltip draw paths.
    auto panels_state = std::make_shared<StagePanelsState>();
    panels_state->selected = sky.GetPath();
    auto window = std::make_unique<Window>();
    window->register_widget(std::make_unique<StageViewerWidget>(
        stage.get(), panels_state));
    window->register_widget(
        std::make_unique<InspectorWidget>(stage.get(), panels_state));
    window->register_function_after_frame([](Window* window) {
        static int frame_count = 0;
        frame_count++;
        if (frame_count > 60) {
            window->close();
        }
    });
    window->run();
    window.reset();
}
