#pragma once

// The view (free-navigation) camera rig — Stage-owned editor state.
//
// The rig is the single owner of the live navigation pose. It never carries
// xform time samples and never renders: its state persists as attributes on
// the hidden /metadata/ViewCamera prim (root layer), so closing/reopening
// the viewport or saving the stage restores the exact view.
//
// Lock semantics (Blender's camera-to-view lock):
//   - UNLOCKED: navigation moves the rig freely; scene cameras untouched.
//   - LOCKED + user navigation: the rig pose is authored onto the locked
//     scene camera (a time sample at the playhead when auto-key is on —
//     that IS the camera-animation authoring workflow; the static default
//     pose when off).
//   - LOCKED + no user input: the locked camera drives the rig (keyed
//     animation during playback, Inspector edits inbetween).
// The arbitration ("user input wins") lives in CameraLockSystem, driven by
// consume_user_interaction().

#include <pxr/base/gf/frustum.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <memory>

#include "camera/api.h"
#include "camera/free_camera.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

enum class CAMERA_API CameraMode {
    FirstPerson,
    ThirdPerson,
};

class CAMERA_API CameraRig {
   public:
    CameraRig();
    ~CameraRig();

    CameraMode mode() const
    {
        return mode_;
    }
    // Switch first/third person, preserving the current pose and speed.
    // persist_pose=false skips writing the new mode's pose attrs — used by
    // EnsureMetadataPrim when RESTORING a persisted mode, so the saved pose
    // survives until LoadPose() reads it back.
    void set_mode(CameraMode mode, bool persist_pose = true);

    BaseCamera* camera()
    {
        return camera_.get();
    }
    const BaseCamera* camera() const
    {
        return camera_.get();
    }
    ThirdPersonCamera* third_person();
    FirstPersonCamera* first_person();

    // ---- persistence (hidden /metadata/ViewCamera) -------------------------
    // Ensure /metadata + /metadata/ViewCamera exist (both marked hidden so
    // they stay out of the stage tree and out of scene-camera discovery),
    // bind the camera to it, migrate a legacy /FreeCamera prim and load the
    // saved state. Idempotent; called per stage open.
    void EnsureMetadataPrim(const pxr::UsdStageRefPtr& stage);
    // Flush rig state (pose + speed + lens) onto the persistence prim.
    void SaveToStage() const;

    // ---- lock ---------------------------------------------------------------
    const pxr::SdfPath& locked_to() const
    {
        return locked_to_;
    }
    void lock_to(const pxr::SdfPath& path)
    {
        locked_to_ = path;
    }
    void unlock()
    {
        locked_to_ = pxr::SdfPath();
    }
    bool locked() const
    {
        return !locked_to_.IsEmpty();
    }

    // ---- interaction arbitration
    // --------------------------------------------- Pose writers outside
    // Animate() (viewport menu, python, tests) flag user interaction; the lock
    // system consumes it (read + reset).
    void notify_user_interaction()
    {
        interaction_mark_ = true;
    }
    bool consume_user_interaction();

    // ---- per-tick
    // ------------------------------------------------------------ Scene-driven
    // follow (third_person:followTarget on the persistence prim) + input
    // integration via the camera's Animate().
    void Animate(double dt);

    // Follow-target attribute access on the persistence prim (the viewport
    // menu toggles this; demo scenes author the same attribute).
    [[nodiscard]] std::string follow_target_string() const;
    void set_follow_target_string(const std::string& path_or_empty);

    // Live-pose frustum: lens from `lens_override` when non-null (the
    // locked scene camera's lens), else the rig lens; transform always the
    // live navigation pose; aspect corrected to `aspect`.
    pxr::GfFrustum view_frustum(
        const pxr::GfCamera* lens_override,
        double aspect) const;

    // Lens persistence helpers (rig:lens* attributes on the metadata prim).
    void SaveLens() const;
    void LoadLens();

   private:
    void migrate_legacy_free_camera(const pxr::UsdStageRefPtr& stage);
    void read_follow_target_attr();

    CameraMode mode_ = CameraMode::ThirdPerson;
    std::unique_ptr<BaseCamera> camera_;
    pxr::SdfPath locked_to_;
    pxr::UsdPrim persist_prim_;
    pxr::UsdStageWeakPtr stage_;
    bool interaction_mark_ = false;
};

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
