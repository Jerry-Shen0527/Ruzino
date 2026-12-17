// Headless camera-rig tests: persistence on the hidden /metadata prim,
// legacy /FreeCamera migration, and the CameraLockSystem's bidirectional
// sync (follow keyed animation / drive the camera from navigation).

#include "camera/camera_lock.hpp"

#include <gtest/gtest.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformable.h>

#include <cmath>

#include "camera/camera_rig.hpp"
#include "camera/keycodes.h"
#include "camera/xform_keyframing.h"

using namespace Ruzino;
using namespace Ruzino::camera;

namespace {

pxr::GfVec3d translation_of(const pxr::UsdPrim& prim, pxr::UsdTimeCode t)
{
    pxr::UsdGeomXformable xformable(prim);
    pxr::GfMatrix4d m(1.0);
    if (!camera::xform::GetLocalTransform(xformable, &m, t))
        return pxr::GfVec3d(1e18);
    return m.ExtractTranslation();
}

void expect_vec3_near(
    const pxr::GfVec3d& a,
    const pxr::GfVec3d& b,
    double tol = 1e-4)
{
    EXPECT_NEAR(a[0], b[0], tol);
    EXPECT_NEAR(a[1], b[1], tol);
    EXPECT_NEAR(a[2], b[2], tol);
}

}  // namespace

TEST(CameraRig, MetadataPrimIsHiddenAndCreated)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    CameraRig rig;
    rig.EnsureMetadataPrim(stage);

    auto metadata = stage->GetPrimAtPath(pxr::SdfPath("/metadata"));
    auto rig_prim = stage->GetPrimAtPath(pxr::SdfPath("/metadata/ViewCamera"));
    ASSERT_TRUE(metadata);
    ASSERT_TRUE(rig_prim);
    EXPECT_TRUE(metadata.IsHidden());
    EXPECT_TRUE(rig_prim.IsHidden());
}

TEST(CameraRig, PoseSurvivesReload)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    {
        CameraRig rig;
        rig.EnsureMetadataPrim(stage);
        ASSERT_TRUE(rig.third_person());
        rig.third_person()->LookAt(
            pxr::GfVec3d(11, 22, 33), pxr::GfVec3d(0, 0, 0));
        rig.SaveToStage();
    }
    // A fresh rig (simulating app restart) restores the saved view.
    CameraRig rig2;
    rig2.EnsureMetadataPrim(stage);
    expect_vec3_near(rig2.camera()->GetPosition(), pxr::GfVec3d(11, 22, 33));
}

TEST(CameraRig, LegacyStaticFreeCameraMigrates)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto legacy =
        pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/FreeCamera"));
    legacy.GetPrim()
        .CreateAttribute(
            pxr::TfToken("third_person:target"),
            pxr::SdfValueTypeNames->Double3)
        .Set(pxr::GfVec3d(1, 2, 3));
    legacy.GetPrim()
        .CreateAttribute(
            pxr::TfToken("third_person:distance"),
            pxr::SdfValueTypeNames->Double)
        .Set(7.0);
    legacy.GetPrim()
        .CreateAttribute(
            pxr::TfToken("third_person:yaw"), pxr::SdfValueTypeNames->Double)
        .Set(0.5);
    legacy.GetPrim()
        .CreateAttribute(
            pxr::TfToken("third_person:pitch"), pxr::SdfValueTypeNames->Double)
        .Set(0.3);

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    EXPECT_EQ(pxr::UsdGeomGetStageUpAxis(stage), pxr::UsdGeomTokens->z);

    auto legacy_prim = stage->GetPrimAtPath(pxr::SdfPath("/FreeCamera"));
    ASSERT_TRUE(legacy_prim);
    EXPECT_TRUE(legacy_prim.IsHidden());  // editor state, not scene content

    auto rig_prim = stage->GetPrimAtPath(pxr::SdfPath("/metadata/ViewCamera"));
    pxr::GfVec3d target;
    ASSERT_TRUE(rig_prim.GetAttribute(pxr::TfToken("third_person:target"))
                    .Get(&target));
    expect_vec3_near(target, pxr::GfVec3d(1, 2, 3));
    ASSERT_TRUE(rig.third_person());
    expect_vec3_near(
        rig.third_person()->GetTargetPosition(), pxr::GfVec3d(1, 2, 3));
}

TEST(CameraRig, LegacyOrbitRespectsAuthoredAxis)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    ASSERT_TRUE(pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y));
    auto legacy =
        pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/FreeCamera"));
    legacy.GetPrim()
        .CreateAttribute(
            pxr::TfToken("third_person:target"),
            pxr::SdfValueTypeNames->Double3)
        .Set(pxr::GfVec3d(0));
    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    EXPECT_EQ(pxr::UsdGeomGetStageUpAxis(stage), pxr::UsdGeomTokens->y);
}

TEST(CameraRig, FirstPersonYawPreservesStageUp)
{
    for (auto axis : { pxr::UsdGeomTokens->y, pxr::UsdGeomTokens->z }) {
        auto stage = pxr::UsdStage::CreateInMemory();
        ASSERT_TRUE(pxr::UsdGeomSetStageUpAxis(stage, axis));
        CameraRig rig;
        rig.EnsureMetadataPrim(stage);
        rig.set_mode(CameraMode::FirstPerson);
        auto* cam = rig.first_person();
        ASSERT_TRUE(cam);
        auto up = axis == pxr::UsdGeomTokens->y ? pxr::GfVec3d(0, 1, 0)
                                               : pxr::GfVec3d(0, 0, 1);
        cam->LookTo(pxr::GfVec3d(0), pxr::GfVec3d(1, 0, 0), up);
        cam->MousePosUpdate(0, 0);
        cam->Animate(0.016);
        cam->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kPress, 0);
        cam->MousePosUpdate(50, 0);
        cam->Animate(0.016);
        expect_vec3_near(cam->GetUp(), up);
        EXPECT_LT(cam->GetDir()[0], 0.99999);
    }
}

TEST(CameraRig, BoardwalkPanAndMovement)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    ASSERT_TRUE(pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y));
    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.set_mode(CameraMode::FirstPerson);
    auto* cam = rig.first_person();
    ASSERT_TRUE(cam);
    const pxr::GfVec3d up(0, 1, 0), forward(0, 0, -1);
    const pxr::GfVec3d eye(0.46, 1.48, 6.5);
    cam->LookTo(eye, forward, up);
    cam->MousePosUpdate(500, 300);
    cam->MouseButtonUpdate(
        camera_keys::kMouseMiddle, camera_keys::kPress, camera_keys::kModShift);
    rig.Animate(0.016);
    expect_vec3_near(cam->GetPosition(), eye);
    cam->MousePosUpdate(580, 340);
    rig.Animate(0.016);
    auto moved = cam->GetPosition();
    EXPECT_LT(moved[0], eye[0]);
    EXPECT_GT(moved[1], eye[1]);
    EXPECT_NEAR(moved[2], eye[2], 1e-6);
    expect_vec3_near(cam->GetUp(), up);
    expect_vec3_near(cam->GetDir(), forward);
    EXPECT_TRUE(rig.consume_user_interaction());
    cam->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kRelease, 0);
    cam->MousePosUpdate(800, 100);
    rig.Animate(0.016);
    expect_vec3_near(cam->GetPosition(), moved);
    cam->KeyboardUpdate(camera_keys::W, 0, camera_keys::kPress, 0);
    rig.Animate(0.25);
    cam->KeyboardUpdate(camera_keys::W, 0, camera_keys::kRelease, 0);
    expect_vec3_near(cam->GetPosition(), moved + 0.25 * forward);

    CameraRig reopened;
    reopened.EnsureMetadataPrim(stage);
    ASSERT_TRUE(reopened.first_person());
    expect_vec3_near(reopened.camera()->GetPosition(), cam->GetPosition());
    expect_vec3_near(reopened.camera()->GetUp(), up);
}

TEST(CameraRig, YUpOrbitSwitchAndResyncPreserveView)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    ASSERT_TRUE(pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y));
    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.set_mode(CameraMode::FirstPerson);
    const pxr::GfVec3d up(0, 1, 0), forward(0, 0, -1);
    const pxr::GfVec3d eye(0.46, 1.48, 6.5);
    rig.first_person()->LookTo(eye, forward, up);
    rig.set_mode(CameraMode::ThirdPerson);
    auto* cam = rig.third_person();
    ASSERT_TRUE(cam);
    rig.Animate(0.016);
    expect_vec3_near(cam->GetPosition(), eye);
    expect_vec3_near(cam->GetUp(), up);
    expect_vec3_near(cam->GetDir(), forward);
    const auto pivot = cam->GetTargetPosition();
    cam->MouseScrollUpdate(0, 1);
    rig.Animate(0.016);
    EXPECT_LT(cam->GetPosition()[2], eye[2]);
    expect_vec3_near(cam->GetTargetPosition(), pivot);
    expect_vec3_near(cam->GetDir(), forward);
    cam->MouseScrollUpdate(0, -1);
    rig.Animate(0.016);
    expect_vec3_near(cam->GetPosition(), eye);
    CameraRig reopened;
    reopened.EnsureMetadataPrim(stage);
    ASSERT_TRUE(reopened.third_person());
    expect_vec3_near(reopened.camera()->GetPosition(), eye);
    expect_vec3_near(reopened.camera()->GetDir(), forward);
    expect_vec3_near(reopened.camera()->GetUp(), up);
    cam->SetView(rig.view_frustum(nullptr, 1.7));
    cam->MouseButtonUpdate(
        camera_keys::kMouseMiddle, camera_keys::kPress, camera_keys::kModShift);
    cam->MousePosUpdate(50, 0);
    rig.Animate(0.016);
    EXPECT_LT(cam->GetPosition()[0], eye[0]);
    expect_vec3_near(cam->GetDir(), forward);
    cam->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kRelease, 0);
    cam->SetCameraStateFromMatrix(eye, forward, up);
    rig.Animate(0.016);
    expect_vec3_near(cam->GetPosition(), eye);
    expect_vec3_near(cam->GetDir(), forward);
    expect_vec3_near(cam->GetUp(), up);
}

TEST(CameraRig, LegacyKeyedFreeCameraAdoptedAsSceneCamera)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto legacy =
        pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/FreeCamera"));
    ASSERT_TRUE(
        camera::xform::AuthorLocalTransform(
            legacy,
            pxr::GfMatrix4d().SetTranslate(pxr::GfVec3d(0, 0, 0)),
            pxr::UsdTimeCode(0.0)));
    ASSERT_TRUE(
        camera::xform::AuthorLocalTransform(
            legacy,
            pxr::GfMatrix4d().SetTranslate(pxr::GfVec3d(4, 0, 0)),
            pxr::UsdTimeCode(24.0)));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);

    auto legacy_prim = stage->GetPrimAtPath(pxr::SdfPath("/FreeCamera"));
    ASSERT_TRUE(legacy_prim);
    // Animated legacy rig stays visible and is marked as the main camera.
    EXPECT_FALSE(stage->HasAuthoredMetadata(pxr::UsdGeomTokens->upAxis));
    EXPECT_FALSE(legacy_prim.IsHidden());
    bool is_main = false;
    ASSERT_TRUE(
        legacy_prim.GetAttribute(pxr::TfToken("camera:main")).Get(&is_main));
    EXPECT_TRUE(is_main);
}

TEST(CameraLock, FollowsKeyedCameraWhileLocked)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto cam = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));
    ASSERT_TRUE(
        camera::xform::AuthorLocalTransform(
            cam,
            pxr::GfMatrix4d().SetTranslate(pxr::GfVec3d(0, 0, 0)),
            pxr::UsdTimeCode(0.0)));
    ASSERT_TRUE(
        camera::xform::AuthorLocalTransform(
            cam,
            pxr::GfMatrix4d().SetTranslate(pxr::GfVec3d(10, 0, 0)),
            pxr::UsdTimeCode(24.0)));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    // Halfway between the keys the view camera sits midway (USD lerps the
    // decomposed translate channel).
    CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(12.0), false);
    expect_vec3_near(rig.camera()->GetPosition(), pxr::GfVec3d(5, 0, 0));

    // A second evaluation with no interaction keeps following (consume
    // resets, does not latch).
    CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(24.0), false);
    expect_vec3_near(rig.camera()->GetPosition(), pxr::GfVec3d(10, 0, 0));
}

TEST(CameraLock, NavigationDrivesCameraAndAutoKeys)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto cam = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    // "Navigate": set a pose and flag user interaction.
    ASSERT_TRUE(rig.third_person());
    rig.third_person()->LookAt(pxr::GfVec3d(3, 4, 5), pxr::GfVec3d(0, 0, 0));
    rig.notify_user_interaction();

    // Auto-key ON: the pose lands as a time sample at the playhead.
    auto res = CameraLockSystem::update(
        rig, stage, pxr::UsdTimeCode(12.0), /*auto_key=*/true);
    EXPECT_TRUE(res.keyed);
    EXPECT_FALSE(res.wrote_default);
    auto prim = stage->GetPrimAtPath(pxr::SdfPath("/ShotCam"));
    expect_vec3_near(
        translation_of(prim, pxr::UsdTimeCode(12.0)), pxr::GfVec3d(3, 4, 5));
    // No static default authored while auto-keying.
    EXPECT_FALSE(res.wrote_default);

    // Auto-key OFF on the now-KEYED camera: navigation updates the
    // playhead sample (a Default write would be shadowed — the old
    // "can't rotate a locked keyed camera" freeze).
    rig.third_person()->LookAt(pxr::GfVec3d(6, 7, 8), pxr::GfVec3d(0, 0, 0));
    rig.notify_user_interaction();
    res = CameraLockSystem::update(
        rig, stage, pxr::UsdTimeCode(12.0), /*auto_key=*/false);
    EXPECT_TRUE(res.keyed);
    EXPECT_FALSE(res.wrote_default);
    expect_vec3_near(
        translation_of(prim, pxr::UsdTimeCode(12.0)), pxr::GfVec3d(6, 7, 8));
}

TEST(CameraLock, AutoKeyOffOnUnkeyedCameraWritesDefault)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto cam = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    rig.third_person()->LookAt(pxr::GfVec3d(2, 3, 4), pxr::GfVec3d(0, 0, 0));
    rig.notify_user_interaction();
    auto res = CameraLockSystem::update(
        rig, stage, pxr::UsdTimeCode(5.0), /*auto_key=*/false);
    // Unkeyed camera + record dot off: plain reframing, no samples.
    EXPECT_FALSE(res.keyed);
    EXPECT_TRUE(res.wrote_default);
    auto prim = stage->GetPrimAtPath(pxr::SdfPath("/ShotCam"));
    expect_vec3_near(
        translation_of(prim, pxr::UsdTimeCode::Default()),
        pxr::GfVec3d(2, 3, 4));
    size_t samples = 0;
    {
        pxr::UsdGeomXformable x(stage->GetPrimAtPath(pxr::SdfPath("/ShotCam")));
        bool resets = false;
        for (auto& op : x.GetOrderedXformOps(&resets))
            samples += op.GetAttr().GetNumTimeSamples();
    }
    EXPECT_EQ(samples, 0u);
}

TEST(CameraLock, UnlockedNavigationNeverTouchesCameras)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    auto cam = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    EXPECT_FALSE(rig.locked());

    rig.third_person()->LookAt(pxr::GfVec3d(9, 9, 9), pxr::GfVec3d(0, 0, 0));
    rig.notify_user_interaction();

    auto res = CameraLockSystem::update(
        rig, stage, pxr::UsdTimeCode(0.0), /*auto_key=*/true);
    EXPECT_FALSE(res.keyed);
    EXPECT_FALSE(res.wrote_default);

    pxr::UsdGeomXformable xformable(
        stage->GetPrimAtPath(pxr::SdfPath("/ShotCam")));
    bool resets = false;
    auto ops = xformable.GetOrderedXformOps(&resets);
    EXPECT_TRUE(ops.empty());  // nothing was authored onto the camera
}

namespace {

// Simulate a middle-drag orbit for `steps` ticks at 8px/3px per step while
// locked, running the full per-tick pipeline (rig Animate + lock update).
void drag_orbit_locked(
    CameraRig& rig,
    const pxr::UsdStageRefPtr& stage,
    int steps)
{
    auto* tc = rig.third_person();
    ASSERT_TRUE(tc);
    tc->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kPress, 0);
    tc->MousePosUpdate(0, 0);
    rig.Animate(1.0 / 60.0);
    CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(0.0), false);
    for (int i = 1; i <= steps; ++i) {
        tc->MousePosUpdate(i * 8.0, i * 3.0);
        rig.Animate(1.0 / 60.0);
        CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(0.0), false);
    }
    tc->MouseButtonUpdate(camera_keys::kMouseMiddle, camera_keys::kRelease, 0);
}

}  // namespace

TEST(CameraLock, OrbitWhileLockedStillRotates)
{
    auto stage = pxr::UsdStage::CreateInMemory();
    pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    // Settle the follow branch ONCE before taking the baseline: /ShotCam
    // has no xform ops, so the first update snaps the rig to the camera's
    // identity pose. A baseline captured before that snap satisfies the
    // assertions below even with the orbit input path completely dead —
    // which is exactly the regression this test exists to catch.
    rig.Animate(1.0 / 60.0);
    CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(0.0), false);

    double yaw0 = rig.third_person()->GetRotationYaw();
    auto pos0 = rig.camera()->GetPosition();

    drag_orbit_locked(rig, stage, 30);

    double dyaw = rig.third_person()->GetRotationYaw() - yaw0;
    if (dyaw > M_PI)
        dyaw -= 2 * M_PI;
    if (dyaw < -M_PI)
        dyaw += 2 * M_PI;
    EXPECT_GT(std::fabs(dyaw), 0.05) << "orbit died after locking";
    EXPECT_TRUE(rig.camera()->GetPosition() != pos0);
}

TEST(CameraLock, OrbitWhileLockedWithStaleFollowTarget)
{
    // A followTarget copied over from a legacy /FreeCamera must not fight
    // the lock: orbiting a locked camera still rotates the view.
    auto stage = pxr::UsdStage::CreateInMemory();
    pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));
    pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Character"));

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.set_follow_target_string("/Character");
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    // Same settle-first rule as OrbitWhileLockedStillRotates: without it
    // the first follow evaluation's snap satisfies the assertion below
    // even when orbit is dead.
    rig.Animate(1.0 / 60.0);
    CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(0.0), false);

    double yaw0 = rig.third_person()->GetRotationYaw();
    drag_orbit_locked(rig, stage, 30);

    double dyaw = rig.third_person()->GetRotationYaw() - yaw0;
    if (dyaw > M_PI)
        dyaw -= 2 * M_PI;
    if (dyaw < -M_PI)
        dyaw += 2 * M_PI;
    EXPECT_GT(std::fabs(dyaw), 0.05) << "follow target froze the locked orbit";
}

TEST(CameraLock, AutoKeyOffOnKeyedCameraUpdatesPlayheadSample)
{
    // The reported freeze: a locked camera that already carries keys
    // (authored earlier with auto-key ON) cannot be rotated anymore once
    // auto-key is OFF. Cause: navigation wrote the Default-time pose,
    // which time-sample shadowing makes invisible, and the follow branch
    // snapped the view straight back to the keyed pose. A keyed camera is
    // the lock's animation authoring surface: navigation must write the
    // playhead sample regardless of the auto-key dot.
    auto stage = pxr::UsdStage::CreateInMemory();
    auto cam = pxr::UsdGeomCamera::Define(stage, pxr::SdfPath("/ShotCam"));
    ASSERT_TRUE(
        camera::xform::AuthorLocalTransform(
            cam,
            pxr::GfMatrix4d().SetTranslate(pxr::GfVec3d(0, 0, 0)),
            pxr::UsdTimeCode(0.0)));  // the stray sample from an earlier
                                      // auto-key session

    CameraRig rig;
    rig.EnsureMetadataPrim(stage);
    rig.lock_to(pxr::SdfPath("/ShotCam"));

    // "Navigate" with auto-key OFF.
    rig.third_person()->LookAt(pxr::GfVec3d(3, 4, 5), pxr::GfVec3d(0, 0, 0));
    rig.notify_user_interaction();
    auto res = CameraLockSystem::update(
        rig, stage, pxr::UsdTimeCode(0.0), /*auto_key=*/false);
    EXPECT_TRUE(res.keyed);
    EXPECT_FALSE(res.wrote_default);

    // Release (no interaction): follow must not snap the view back to the
    // stale keyed pose — the playhead sample now holds the navigated pose.
    for (int i = 0; i < 5; ++i) {
        CameraLockSystem::update(rig, stage, pxr::UsdTimeCode(0.0), false);
    }
    expect_vec3_near(rig.camera()->GetPosition(), pxr::GfVec3d(3, 4, 5));
}
