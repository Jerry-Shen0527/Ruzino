#include "camera/camera_rig.hpp"

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/range1f.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <spdlog/spdlog.h>

#include <string>

#include "camera/xform_keyframing.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

namespace {

    const pxr::TfToken kHidden("hidden");
    const pxr::SdfPath kRigPrimPath("/metadata/ViewCamera");
    const pxr::SdfPath kLegacyFreeCameraPath("/FreeCamera");

    void mark_hidden(const pxr::UsdPrim& prim)
    {
        if (prim && !prim.IsHidden())
            prim.SetMetadata(kHidden, true);
    }

    bool prim_has_transform_keys(const pxr::UsdPrim& prim)
    {
        if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
            return false;
        pxr::UsdGeomXformable xformable(prim);
        bool resets = false;
        for (auto& op : xformable.GetOrderedXformOps(&resets)) {
            if (op.GetAttr().GetNumTimeSamples() > 0)
                return true;
        }
        return false;
    }

    // Copy an authored attribute value (same name, same type) between prims in
    // the root layer; no-op when the source has nothing authored.
    void copy_attr_if_authored(
        const pxr::UsdPrim& from,
        const pxr::UsdPrim& to,
        const pxr::TfToken& name)
    {
        // All migrated names are CUSTOM attributes (no schema fallback), so a
        // resolved Get() is exactly "has an authored value" - more robust than
        // HasAuthoredValue() across USD versions.
        auto attr = from.GetAttribute(name);
        if (!attr)
            return;
        pxr::VtValue value;
        if (!attr.Get(&value) || value.IsEmpty())
            return;
        to.CreateAttribute(name, attr.GetTypeName()).Set(value);
    }

}  // namespace

CameraRig::CameraRig()
{
    camera_ = std::make_unique<ThirdPersonCamera>();
    auto* third = static_cast<ThirdPersonCamera*>(camera_.get());
    third->LookAt(pxr::GfVec3d{ 5, 5, 5 }, pxr::GfVec3d{ 0, 0, 0 });
}

CameraRig::~CameraRig() = default;

ThirdPersonCamera* CameraRig::third_person()
{
    return mode_ == CameraMode::ThirdPerson
               ? static_cast<ThirdPersonCamera*>(camera_.get())
               : nullptr;
}

FirstPersonCamera* CameraRig::first_person()
{
    return mode_ == CameraMode::FirstPerson
               ? static_cast<FirstPersonCamera*>(camera_.get())
               : nullptr;
}

void CameraRig::set_mode(CameraMode mode, bool persist_pose)
{
    if (mode == mode_ || !camera_)
        return;

    // Preserve pose + speed (and the lens) across the switch.
    pxr::GfVec3d pos = camera_->GetPosition();
    pxr::GfVec3d dir = camera_->GetDir();
    pxr::GfVec3d up = camera_->GetUp();
    double speed = camera_->GetMoveSpeed();
    pxr::GfCamera lens = camera_->lens();

    if (mode == CameraMode::ThirdPerson) {
        camera_ = std::make_unique<ThirdPersonCamera>();
        auto* third = static_cast<ThirdPersonCamera*>(camera_.get());
        // Resolve the stage up axis before converting to orbit angles.
        third->BindPersistencePrim(persist_prim_);
        if (persist_pose)
            third->LookTo(pos, dir, 10.0);
    }
    else {
        camera_ = std::make_unique<FirstPersonCamera>();
        auto* first = static_cast<FirstPersonCamera*>(camera_.get());
        first->BindPersistencePrim(persist_prim_);
        first->LookTo(pos, dir, up);
    }
    camera_->SetMoveSpeed(speed);
    camera_->SetLens(lens);
    mode_ = mode;

    // The mode is part of the persisted view (rig:mode on the metadata
    // prim): without it, reopening the stage always comes back in third
    // person and the first-person rig:* pose attrs are never read back.
    if (persist_prim_) {
        pxr::UsdEditContext edit_ctx(
            persist_prim_.GetStage(), persist_prim_.GetStage()->GetRootLayer());
        persist_prim_
            .CreateAttribute(
                pxr::TfToken("rig:mode"), pxr::SdfValueTypeNames->Int)
            .Set(static_cast<int>(mode_));
    }
    if (persist_pose)
        camera_->SavePose();
}

void CameraRig::EnsureMetadataPrim(const pxr::UsdStageRefPtr& stage)
{
    if (!stage)
        return;

    {
        pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
        auto metadata = stage->DefinePrim(pxr::SdfPath("/metadata"));
        mark_hidden(metadata);
        persist_prim_ = stage->DefinePrim(kRigPrimPath);
        mark_hidden(persist_prim_);
    }
    stage_ = stage;

    migrate_legacy_free_camera(stage);

    // The mode is part of the persisted view: restore it BEFORE LoadPose()
    // so the pose attrs written by that mode's SavePose are the ones read
    // back (persist_pose=false keeps the saved pose on the prim intact).
    int mode_i = -1;
    persist_prim_.GetAttribute(pxr::TfToken("rig:mode")).Get(&mode_i);
    if (mode_i == static_cast<int>(CameraMode::FirstPerson) ||
        mode_i == static_cast<int>(CameraMode::ThirdPerson)) {
        set_mode(static_cast<CameraMode>(mode_i), /*persist_pose=*/false);
    }

    if (camera_) {
        camera_->BindPersistencePrim(persist_prim_);
        camera_->LoadPose();
    }
    LoadLens();

    // First contact with an empty stage: persist the default pose.
    if (persist_prim_ &&
        !persist_prim_.GetAttribute(pxr::TfToken("third_person:target"))) {
        SaveToStage();
    }
}

void CameraRig::migrate_legacy_free_camera(const pxr::UsdStageRefPtr& stage)
{
    auto legacy = stage->GetPrimAtPath(kLegacyFreeCameraPath);
    if (!legacy)
        return;

    // Old editor files stored a Z-up orbit on /FreeCamera but omitted
    // upAxis. USD's Y fallback then puts the sky on its side. A camera
    // name alone is insufficient evidence, and authored axes always win.
    if (!stage->HasAuthoredMetadata(pxr::UsdGeomTokens->upAxis) &&
        legacy.IsA<pxr::UsdGeomCamera>() &&
        legacy.GetAttribute(pxr::TfToken("third_person:target"))
            .HasAuthoredValueOpinion()) {
        pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
        pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
    }

    if (prim_has_transform_keys(legacy)) {
        // Animated legacy rig: it IS scene content now — adopt it as the
        // main scene camera (marker read by Stage camera discovery). Keep
        // it visible; the rig itself stays free. Only mark when no other
        // camera already claims camera:main: this migration re-runs on
        // every stage open, and re-marking would silently override a main
        // camera the user picked later.
        bool has_main = false;
        for (const auto& cam_prim : stage->Traverse()) {
            if (!cam_prim.IsA<pxr::UsdGeomCamera>())
                continue;
            bool main = false;
            if (cam_prim.GetAttribute(pxr::TfToken("camera:main")).Get(&main) &&
                main) {
                has_main = true;
                break;
            }
        }
        if (!has_main) {
            pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
            legacy
                .CreateAttribute(
                    pxr::TfToken("camera:main"),
                    pxr::SdfValueTypeNames->Bool,
                    /*custom=*/false)
                .Set(true);
            spdlog::info(
                "[CameraRig] Legacy /FreeCamera has transform keys — "
                "adopted as a scene camera (camera:main)");
        }
        return;
    }

    // Static legacy rig: pure editor state — move it onto the hidden
    // metadata prim and hide the old prim (kept for reference, never
    // deleted: usdview caches make deletion unsafe).
    {
        pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
        for (const char* name : { "third_person:target",
                                  "third_person:distance",
                                  "third_person:yaw",
                                  "third_person:pitch",
                                  "third_person:followTarget",
                                  "move_speed",
                                  "focalLength",
                                  "horizontalAperture",
                                  "verticalAperture",
                                  "horizontalApertureOffset",
                                  "verticalApertureOffset",
                                  "clippingRange",
                                  "fStop",
                                  "focusDistance" }) {
            copy_attr_if_authored(legacy, persist_prim_, pxr::TfToken(name));
        }
        mark_hidden(legacy);
    }

    // A static legacy pose with no spherical attrs still carries the view
    // in its xform op — load that pose into the rig.
    if (camera_ &&
        !persist_prim_.GetAttribute(pxr::TfToken("third_person:target"))) {
        pxr::UsdGeomXformable xformable(legacy);
        pxr::GfMatrix4d local(1.0);
        if (camera::xform::GetLocalTransform(
                xformable, &local, pxr::UsdTimeCode::Default())) {
            camera_->SetPoseFromMatrix(local);
        }
    }
    spdlog::info(
        "[CameraRig] Migrated static /FreeCamera state onto "
        "/metadata/ViewCamera (legacy prim hidden)");
}

void CameraRig::SaveToStage() const
{
    if (camera_ && persist_prim_)
        camera_->SavePose();
    SaveLens();
}

void CameraRig::SaveLens() const
{
    if (!persist_prim_)
        return;
    pxr::UsdEditContext edit_ctx(
        persist_prim_.GetStage(), persist_prim_.GetStage()->GetRootLayer());
    const auto& lens = camera_ ? camera_->lens() : pxr::GfCamera();
    persist_prim_
        .CreateAttribute(
            pxr::TfToken("focalLength"), pxr::SdfValueTypeNames->Float)
        .Set(lens.GetFocalLength());
    persist_prim_
        .CreateAttribute(
            pxr::TfToken("horizontalAperture"), pxr::SdfValueTypeNames->Float)
        .Set(lens.GetHorizontalAperture());
    persist_prim_
        .CreateAttribute(
            pxr::TfToken("verticalAperture"), pxr::SdfValueTypeNames->Float)
        .Set(lens.GetVerticalAperture());
    persist_prim_
        .CreateAttribute(
            pxr::TfToken("clippingRange"), pxr::SdfValueTypeNames->Float2)
        .Set(
            pxr::GfVec2f(
                lens.GetClippingRange().GetMin(),
                lens.GetClippingRange().GetMax()));
}

void CameraRig::LoadLens()
{
    if (!persist_prim_ || !camera_)
        return;
    pxr::GfCamera lens = camera_->lens();
    float f;
    pxr::GfVec2f clip;
    if (persist_prim_.GetAttribute(pxr::TfToken("focalLength")).Get(&f))
        lens.SetFocalLength(f);
    if (persist_prim_.GetAttribute(pxr::TfToken("horizontalAperture")).Get(&f))
        lens.SetHorizontalAperture(f);
    if (persist_prim_.GetAttribute(pxr::TfToken("verticalAperture")).Get(&f))
        lens.SetVerticalAperture(f);
    if (persist_prim_.GetAttribute(pxr::TfToken("clippingRange")).Get(&clip))
        lens.SetClippingRange(
            pxr::GfRange1f(clip[0] > 0.0f ? clip[0] : 1.0f, clip[1]));
    camera_->SetLens(lens);
}

bool CameraRig::consume_user_interaction()
{
    bool now = interaction_mark_ ||
               (camera_ && camera_->ConsumeInteractionLastFrame());
    interaction_mark_ = false;
    return now;
}

void CameraRig::Animate(double dt)
{
    if (!camera_)
        return;
    read_follow_target_attr();
    camera_->Animate(dt);
}

std::string CameraRig::follow_target_string() const
{
    if (!persist_prim_)
        return {};
    std::string path;
    persist_prim_.GetAttribute(pxr::TfToken("third_person:followTarget"))
        .Get(&path);
    return path;
}

void CameraRig::set_follow_target_string(const std::string& path_or_empty)
{
    if (!persist_prim_)
        return;
    {
        pxr::UsdEditContext edit_ctx(
            persist_prim_.GetStage(), persist_prim_.GetStage()->GetRootLayer());
        persist_prim_
            .CreateAttribute(
                pxr::TfToken("third_person:followTarget"),
                pxr::SdfValueTypeNames->String)
            .Set(path_or_empty);
    }
    read_follow_target_attr();
}

void CameraRig::read_follow_target_attr()
{
    auto* third = third_person();
    if (!third || !persist_prim_)
        return;

    // Scene-driven camera follow: the rig prim carries
    // third_person:followTarget = "/Character" (authored by demo scenes or
    // the viewport menu). Read it each tick and hand it to the camera.
    std::string follow_path;
    double follow_height = 1.0;
    bool has =
        persist_prim_.GetAttribute(pxr::TfToken("third_person:followTarget"))
            .Get(&follow_path) &&
        !follow_path.empty();
    if (has && third->GetFollowTarget() != pxr::SdfPath(follow_path)) {
        persist_prim_
            .GetAttribute(pxr::TfToken("third_person:followHeightOffset"))
            .Get(&follow_height);
        third->SetFollowTarget(
            pxr::SdfPath(follow_path),
            follow_height > 0.0 ? follow_height : 1.0);
    }
    else if (!has && third->HasFollowTarget()) {
        third->ClearFollowTarget();
    }
}

pxr::GfFrustum CameraRig::view_frustum(
    const pxr::GfCamera* lens_override,
    double aspect) const
{
    pxr::GfCamera cam = lens_override
                            ? *lens_override
                            : (camera_ ? camera_->lens() : pxr::GfCamera());
    cam.SetTransform(
        camera_ ? camera_->GetWorldToViewMatrix().GetInverse()
                : pxr::GfMatrix4d(1.0));

    pxr::GfFrustum frustum = cam.GetFrustum();
    double fov, aspect_ratio, near_distance, far_distance;
    frustum.GetPerspective(&fov, &aspect_ratio, &near_distance, &far_distance);
    frustum.SetPerspective(fov, aspect, near_distance, far_distance);
    return frustum;
}

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
