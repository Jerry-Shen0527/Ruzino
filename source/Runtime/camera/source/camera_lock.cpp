#include "camera/camera_lock.hpp"

#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usdGeom/xformable.h>

#include "camera/xform_keyframing.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

namespace {

    bool xform_has_time_samples(const pxr::UsdGeomXformable& xformable)
    {
        bool resets = false;
        for (auto& op : xformable.GetOrderedXformOps(&resets)) {
            if (op.GetAttr().GetNumTimeSamples() > 0)
                return true;
        }
        return false;
    }

}  // namespace

CameraLockResult CameraLockSystem::update(
    CameraRig& rig,
    const pxr::UsdStageRefPtr& stage,
    pxr::UsdTimeCode render_time,
    bool auto_key)
{
    CameraLockResult result;
    // Consume BEFORE any early return: a mark set while unlocked/invalid
    // must not survive into the first evaluation after the state heals,
    // or it would flip that evaluation into the rig->camera write branch.
    const bool user_interaction = rig.consume_user_interaction();
    if (!rig.locked() || !stage || !rig.camera())
        return result;

    auto prim = stage->GetPrimAtPath(rig.locked_to());
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
        return result;
    pxr::UsdGeomXformable xformable(prim);

    if (user_interaction) {
        // Navigation drives the camera. Written as the LOCAL transform —
        // lock targets are expected at stage root (local == world there).
        //
        // Write time: auto-key gates only cameras that carry NO keys yet.
        // Once the camera has samples, a Default-time write is shadowed at
        // every time query (the USD gotcha) — the edit is invisible and
        // the follow branch snaps the view straight back to the keyed
        // pose, which reads as "locked cameras can't be rotated". A locked
        // camera IS the animation authoring surface, so navigation writes
        // the playhead sample.
        bool has_keys = xform_has_time_samples(xformable);
        pxr::UsdTimeCode write_time =
            (auto_key || has_keys) ? render_time : pxr::UsdTimeCode::Default();
        pxr::UsdEditContext edit_ctx(
            prim.GetStage(), prim.GetStage()->GetRootLayer());
        pxr::GfMatrix4d local = rig.camera()->GetCameraToWorldMatrix();
        bool ok =
            camera::xform::AuthorLocalTransform(xformable, local, write_time);
        result.keyed = (auto_key || has_keys) && ok;
        result.wrote_default = !auto_key && !has_keys && ok;
        return result;
    }

    // Follow: the camera drives the rig — its keyed animation during
    // playback (slerp-interpolated decomposed samples), Inspector/gizmo
    // edits inbetween. The third-person spherical state is resynced so the
    // next Animate() reproduces the sampled pose instead of snapping back.
    pxr::GfMatrix4d local(1.0);
    if (camera::xform::GetLocalTransform(xformable, &local, render_time)) {
        rig.camera()->SetPoseFromMatrix(local);
        if (auto* third = rig.third_person())
            third->ResyncSphericalFromPose();
    }
    return result;
}

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
