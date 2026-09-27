// Repro: orbit a camera locked from the view rig, through the REAL
// Stage::tick path (notices, follow-target attr read, lock system).
#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>

#include "camera/free_camera.hpp"
#include "camera/keycodes.h"
#include "pxr/usd/usdGeom/camera.h"
#include "stage/stage.hpp"

using namespace Ruzino;

// The user's exact sequence: a legacy KEYED /FreeCamera (adopted as a
// visible scene camera by the rig migration) carrying a followTarget, then
// create_camera_from_view (defines + locks camera_0), then the legacy prim
// is deleted, then a middle-drag orbit.
TEST(LockedOrbitStage, OrbitAfterLegacyKeyedFreeCameraDeleted)
{
    std::error_code ec;
    std::filesystem::remove("test_legacy_orbit.usda", ec);
    const char* scene = R"usda(#usda 1.0
(
    upAxis = "Z"
)
def Camera "FreeCamera"
{
    double3 xformOp:translate.timeSamples = { 0: (5, 5, 5), 10: (6, 5, 5) }
    uniform token[] xformOpOrder = ["xformOp:translate"]
    custom double3 third_person:target = (0, 0, 1)
    custom double third_person:distance = 5.5
    custom double third_person:yaw = 1.5708
    custom double third_person:pitch = 0.31
    custom string third_person:followTarget = "/Character"
}
def Xform "Character"
{
}
)usda";
    {
        std::ofstream f("test_legacy_orbit.usda");
        f << scene;
    }
    auto stage = create_global_stage("test_legacy_orbit.usda");

    // create_camera_from_view: defines /Cameras/camera_0 at the rig pose,
    // marks it main and locks.
    auto cam_path = stage->create_camera_from_view();
    ASSERT_FALSE(cam_path.IsEmpty());

    // The user then deletes the legacy prim.
    stage->remove_prim(pxr::SdfPath("/FreeCamera"));

    auto& rig = stage->get_camera_rig();
    ASSERT_EQ(rig.locked_to(), pxr::SdfPath("/Cameras/camera_0"));
    auto* tc = rig.third_person();
    ASSERT_TRUE(tc);
    // Settle the first follow evaluation before the baseline (see the
    // camera_lock orbit tests): without it a pose snap alone satisfies
    // the assertion below even with orbit dead.
    stage->tick(1.f / 60.f);
    double yaw0 = tc->GetRotationYaw();

    tc->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kPress, 0);
    tc->MousePosUpdate(0, 0);
    stage->tick(1.f / 60.f);
    for (int i = 1; i <= 30; ++i) {
        tc->MousePosUpdate(i * 8.0, i * 3.0);
        stage->tick(1.f / 60.f);
    }

    double dyaw = tc->GetRotationYaw() - yaw0;
    if (dyaw > M_PI)
        dyaw -= 2 * M_PI;
    if (dyaw < -M_PI)
        dyaw += 2 * M_PI;
    EXPECT_GT(std::fabs(dyaw), 0.05)
        << "orbit died after legacy /FreeCamera was deleted";
}

TEST(LockedOrbitStage, OrbitThroughRealTick)
{
    std::error_code ec;
    std::filesystem::remove("test_locked_orbit.usdc", ec);
    auto stage = create_global_stage("test_locked_orbit.usdc");

    // Scene camera + a follow-target prim (as demo scenes author).
    pxr::UsdGeomCamera::Define(
        stage->get_usd_stage(), pxr::SdfPath("/camera_0"));
    pxr::UsdGeomXform::Define(
        stage->get_usd_stage(), pxr::SdfPath("/Character"));

    auto& rig = stage->get_camera_rig();
    rig.lock_to(pxr::SdfPath("/camera_0"));

    auto* tc = rig.third_person();
    ASSERT_TRUE(tc);
    // Same settle-first rule: /camera_0 has no xform ops and the first
    // tick snaps the rig to its identity pose, which alone would satisfy
    // the assertion below even with orbit dead.
    stage->tick(1.f / 60.f);
    double yaw0 = tc->GetRotationYaw();

    tc->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kPress, 0);
    tc->MousePosUpdate(0, 0);
    stage->tick(1.f / 60.f);
    for (int i = 1; i <= 30; ++i) {
        tc->MousePosUpdate(i * 8.0, i * 3.0);
        stage->tick(1.f / 60.f);
    }
    tc->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kRelease, 0);

    double dyaw = tc->GetRotationYaw() - yaw0;
    if (dyaw > M_PI)
        dyaw -= 2 * M_PI;
    if (dyaw < -M_PI)
        dyaw += 2 * M_PI;
    EXPECT_GT(std::fabs(dyaw), 0.05) << "orbit died through Stage::tick";
}
