#pragma once

// Free-navigation cameras (moved from usdview_widget/src/free_camera.hpp).
//
// BaseCamera no longer subclasses pxr::UsdGeomCamera: the view camera is
// EDITOR STATE, not scene content. It lives in the CameraRig (Stage-owned),
// persists as custom attributes on the hidden /metadata/ViewCamera prim and
// never carries xform time samples. Scene cameras users animate are ordinary
// UsdGeomCamera prims, synchronized with the rig through the camera lock.

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xformable.h>

#include <array>
#include <optional>
#include <unordered_map>

#include "camera/api.h"
#include "camera/keycodes.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

class CAMERA_API BaseCamera {
   public:
    BaseCamera();
    virtual ~BaseCamera() = default;

    // Raw input forwarding (GLFW codes; the viewport widget calls these
    // directly from its IWidget callbacks).
    virtual void KeyboardUpdate(int key, int scancode, int action, int mods)
    {
    }
    virtual void MousePosUpdate(double xpos, double ypos)
    {
    }
    virtual void MouseButtonUpdate(int button, int action, int mods)
    {
    }
    virtual void MouseScrollUpdate(double xoffset, double yoffset)
    {
    }
    virtual void JoystickButtonUpdate(int button, bool pressed)
    {
    }
    virtual void JoystickUpdate(int axis, double value)
    {
    }
    virtual void Animate(double deltaT)
    {
    }

    void SetMoveSpeed(double value)
    {
        m_MoveSpeed = value;
    }
    void SetRotateSpeed(double value)
    {
        m_RotateSpeed = value;
    }
    double GetMoveSpeed() const
    {
        return m_MoveSpeed;
    }

    [[nodiscard]] const pxr::GfMatrix4d& GetWorldToViewMatrix() const
    {
        return m_MatWorldToView;
    }
    [[nodiscard]] pxr::GfMatrix4d GetCameraToWorldMatrix() const
    {
        return m_MatWorldToView.GetInverse();
    }
    [[nodiscard]] const pxr::GfVec3d& GetPosition() const
    {
        return m_CameraPos;
    }
    [[nodiscard]] const pxr::GfVec3d& GetDir() const
    {
        return m_CameraDir;
    }
    [[nodiscard]] const pxr::GfVec3d& GetUp() const
    {
        return m_CameraUp;
    }

    // Lens parameters (replaces the old GetCamera()/UsdGeomCamera schema
    // attrs). Defaults match the old InitializeCameraAttributes: 50mm,
    // 20.955 x 15.2908 aperture, clipping 1..2000. Only the lens half of
    // the GfCamera is used; the transform comes from the live pose.
    [[nodiscard]] const pxr::GfCamera& lens() const
    {
        return m_Lens;
    }
    void SetLens(const pxr::GfCamera& lens)
    {
        m_Lens = lens;
    }

    // Persistence binding: the hidden metadata prim this rig state is
    // authored on (root layer). Also gives the follow-target resolver its
    // stage.
    void BindPersistencePrim(const pxr::UsdPrim& prim);
    [[nodiscard]] const pxr::UsdPrim& GetPersistencePrim() const
    {
        return m_PersistPrim;
    }
    [[nodiscard]] pxr::UsdStageWeakPtr GetStage() const
    {
        return m_Stage;
    }
    bool IsYUp() const { return m_YUp; }
    pxr::GfVec3d WorldUp() const
    {
        return m_YUp ? pxr::GfVec3d(0, 1, 0) : pxr::GfVec3d(0, 0, 1);
    }

    // Capture/restore the pose without USD xform semantics — the lock
    // system samples scene cameras into the rig with SetPoseFromMatrix.
    void SetPoseFromMatrix(const pxr::GfMatrix4d& cam_to_world);
    // Mark the current pose as user-driven for this tick (external pose
    // writers such as ViewManipulate go through here).
    void MarkInteraction();

    // Persist/restore pose + move speed as attributes on the persistence
    // prim. ThirdPerson stores spherical state, FirstPerson the raw pose.
    virtual void SavePose() const;
    virtual void LoadPose();

    // True when user input changed the pose in the last Animate() call.
    bool HadInteractionLastFrame() const
    {
        return m_HadInteractionLastFrame;
    }
    // Read + reset that flag (the lock arbitration consumes it exactly once
    // per evaluation; a second update() without an intervening Animate()
    // must not re-consume the same input).
    bool ConsumeInteractionLastFrame()
    {
        bool v = m_HadInteractionLastFrame;
        m_HadInteractionLastFrame = false;
        return v;
    }

   protected:
    void BaseLookAt(
        pxr::GfVec3d cameraPos,
        pxr::GfVec3d cameraTarget,
        pxr::GfVec3d cameraUp = pxr::GfVec3d{ 0.0, 0.0, 1.0 });  // Z-up
    void UpdateWorldToView();

    // Author `move_speed` on the persistence prim (kept as an attr so the
    // choice survives reloads).
    void PersistMoveSpeed() const;
    void LoadMoveSpeed();

    // True once when MarkInteraction() was called since the last Animate().
    bool ConsumePendingInteraction();

    pxr::GfCamera m_Lens;
    pxr::GfMatrix4d m_MatWorldToView = pxr::GfMatrix4d(1.0);

    pxr::GfVec3d m_CameraPos = pxr::GfVec3d(0.0);
    pxr::GfVec3d m_CameraDir = pxr::GfVec3d(1.0, 0.0, 0.0);
    pxr::GfVec3d m_CameraUp = pxr::GfVec3d(0.0, 0.0, 1.0);  // Z-up
    pxr::GfVec3d m_CameraRight = pxr::GfVec3d(0.0, -1.0, 0.0);

    double m_MoveSpeed = 1;
    double m_RotateSpeed = .05;

    bool m_HadInteractionLastFrame = false;
    // Out-of-band pose writers (wheel zoom, ViewManipulate) fire between
    // ticks; Animate() folds this into the per-tick interaction flag so
    // the camera lock still sees them as user-driven.
    bool m_PendingExternalInteraction = false;
    bool m_YUp = false;

    pxr::UsdPrim m_PersistPrim;
    pxr::UsdStageWeakPtr m_Stage;
};

class CAMERA_API FirstPersonCamera : public BaseCamera {
   public:
    FirstPersonCamera() = default;

    void KeyboardUpdate(int key, int scancode, int action, int mods) override;
    void MousePosUpdate(double xpos, double ypos) override;
    void MouseButtonUpdate(int button, int action, int mods) override;
    void Animate(double deltaT) override;
    void AnimateSmooth(double deltaT);

    void MouseScrollUpdate(double xoffset, double yoffset) override;

    void LookAt(
        pxr::GfVec3d cameraPos,
        pxr::GfVec3d cameraTarget,
        pxr::GfVec3d cameraUp = pxr::GfVec3d{ 0.0, 0.0, 1.0 });  // Z-up
    void LookTo(
        pxr::GfVec3d cameraPos,
        pxr::GfVec3d cameraDir,
        pxr::GfVec3d cameraUp = pxr::GfVec3d{ 0.0, 0.0, 1.0 });  // Z-up

    void SavePose() const override;
    void LoadPose() override;

   private:
    std::pair<bool, pxr::GfRotation> AnimateRoll(
        pxr::GfRotation initialRotation);
    std::pair<bool, pxr::GfVec3d> AnimateTranslation(double deltaT);
    void UpdateCamera(
        pxr::GfVec3d cameraMoveVec,
        pxr::GfRotation cameraRotation);

    pxr::GfVec2d mousePos{ 0.0 };
    pxr::GfVec2d mousePosPrev{ 0.0 };
    pxr::GfVec2d mousePosDamp{ 0.0 };
    bool isMoving = false;
    bool pan_drag = false;

    typedef enum {
        MoveUp,
        MoveDown,
        MoveLeft,
        MoveRight,
        MoveForward,
        MoveBackward,

        YawRight,
        YawLeft,
        PitchUp,
        PitchDown,
        RollLeft,
        RollRight,

        SpeedUp,
        SlowDown,

        KeyboardControlCount,
    } KeyboardControls;

    typedef enum {
        Left,
        Middle,
        Right,

        MouseButtonCount,
        MouseButtonFirst = Left,
    } MouseButtons;

    const std::unordered_map<int, int> keyboardMap = {
        { camera_keys::Q, KeyboardControls::MoveDown },
        { camera_keys::E, KeyboardControls::MoveUp },
        { camera_keys::A, KeyboardControls::MoveLeft },
        { camera_keys::D, KeyboardControls::MoveRight },
        { camera_keys::W, KeyboardControls::MoveForward },
        { camera_keys::S, KeyboardControls::MoveBackward },
        { camera_keys::Left, KeyboardControls::YawLeft },
        { camera_keys::Right, KeyboardControls::YawRight },
        { camera_keys::Up, KeyboardControls::PitchUp },
        { camera_keys::Down, KeyboardControls::PitchDown },
        { camera_keys::Z, KeyboardControls::RollLeft },
        { camera_keys::C, KeyboardControls::RollRight },
        { camera_keys::LeftShift, KeyboardControls::SpeedUp },
        { camera_keys::RightShift, KeyboardControls::SpeedUp },
        { camera_keys::LeftControl, KeyboardControls::SlowDown },
        { camera_keys::RightControl, KeyboardControls::SlowDown },
    };

    const std::unordered_map<int, int> mouseButtonMap = {
        { camera_keys::kMouseLeft, MouseButtons::Left },
        { camera_keys::kMouseMiddle, MouseButtons::Middle },
        { camera_keys::kMouseRight, MouseButtons::Right },
    };

    std::array<bool, KeyboardControls::KeyboardControlCount> keyboardState = {
        false
    };
    std::array<bool, MouseButtons::MouseButtonCount> mouseButtonState = {
        false
    };
};

class CAMERA_API ThirdPersonCamera : public BaseCamera {
   public:
    void KeyboardUpdate(int key, int scancode, int action, int mods) override;
    void MousePosUpdate(double xpos, double ypos) override;
    void MouseButtonUpdate(int button, int action, int mods) override;
    void MouseScrollUpdate(double xoffset, double yoffset) override;
    void JoystickButtonUpdate(int button, bool pressed) override;
    void JoystickUpdate(int axis, double value) override;
    void Animate(double deltaT) override;

    pxr::GfVec3d GetTargetPosition() const
    {
        return m_TargetPos;
    }
    void SetTargetPosition(pxr::GfVec3d position)
    {
        m_TargetPos = position;
    }

    double GetDistance() const
    {
        return m_Distance;
    }
    void SetDistance(double distance)
    {
        m_Distance = distance;
    }

    double GetRotationYaw() const
    {
        return m_Yaw;
    }
    double GetRotationPitch() const
    {
        return m_Pitch;
    }
    void SetRotation(double yaw, double pitch);

    // Set camera state directly from position, direction and up vectors
    // This is used by ViewManipulate to preserve the exact camera
    // orientation; marks the pose as user-driven (lock arbitration).
    void SetCameraStateFromMatrix(
        const pxr::GfVec3d& position,
        const pxr::GfVec3d& direction,
        const pxr::GfVec3d& up);

    double GetMaxDistance() const
    {
        return m_MaxDistance;
    }
    void SetMaxDistance(double value)
    {
        m_MaxDistance = value;
    }

    void SetView(const pxr::GfFrustum& view);

    void LookAt(pxr::GfVec3d cameraPos, pxr::GfVec3d cameraTarget);
    void LookTo(
        pxr::GfVec3d cameraPos,
        pxr::GfVec3d cameraDir,
        std::optional<double> targetDistance = std::optional<double>());
    void CartesianToSpherical(
        const pxr::GfVec3d& cartesian,
        double& azimuth,
        double& elevation,
        double& length);

    // Rebuild the spherical orbit state (target/yaw/pitch, keeping the
    // current distance) from the current cartesian pose. Called when the
    // pose was set externally (camera lock follow) so the next Animate()
    // reproduces it instead of snapping back.
    void ResyncSphericalFromPose();

    // Persistence: spherical state as third_person:* attributes on the
    // persistence prim.
    void SavePose() const override;
    void LoadPose() override;

    // Follow mode: keep the orbit target glued (with smoothing) to a prim's
    // world position, e.g. a walking character root. Mouse orbit, panning
    // and wheel zoom keep working on top; clearing the path releases the
    // camera. height_offset lifts the tracked point (chest-height framing).
    void SetFollowTarget(const pxr::SdfPath& path, double height_offset = 1.0)
    {
        if (path != m_FollowTargetPath)
            m_HadFollowTarget = false;  // snap on (re)acquire
        m_FollowTargetPath = path;
        m_FollowHeightOffset = height_offset;
    }
    void ClearFollowTarget()
    {
        m_FollowTargetPath = pxr::SdfPath();
    }
    bool HasFollowTarget() const
    {
        return !m_FollowTargetPath.IsEmpty();
    }
    const pxr::SdfPath& GetFollowTarget() const
    {
        return m_FollowTargetPath;
    }

   private:
    bool AnimateFollowTarget(double deltaT);
    bool AnimateOrbit(double deltaT);
    bool AnimateTranslation(const pxr::GfMatrix3d& viewMatrix);
    // Shared reconstruction of the cartesian pose from the spherical state.
    void UpdatePoseFromSpherical();

    pxr::GfMatrix4d m_ProjectionMatrix = pxr::GfMatrix4d(1.0);
    pxr::GfMatrix4d m_InverseProjectionMatrix = pxr::GfMatrix4d(1.0);
    pxr::GfVec2d m_ViewportSize = pxr::GfVec2d(0.0);

    pxr::GfVec2d m_MousePos = pxr::GfVec2d(0.0);
    pxr::GfVec2d m_MousePosPrev = pxr::GfVec2d(0.0);

    pxr::GfVec3d m_TargetPos = pxr::GfVec3d(0.0);
    double m_Distance = 30.0;

    double m_MinDistance = 0.0;
    double m_MaxDistance = std::numeric_limits<double>::max();

    double m_Yaw = 0.0;
    double m_Pitch = 0.0;

    double m_DeltaYaw = 0.0;
    double m_DeltaPitch = 0.0;
    double m_DeltaDistance = 0.0;

    typedef enum {
        HorizontalPan,

        KeyboardControlCount,
    } KeyboardControls;

    const std::unordered_map<int, int> keyboardMap = {
        { 342, KeyboardControls::HorizontalPan },  // GLFW_KEY_LEFT_ALT
    };

    typedef enum {
        Left,
        Middle,
        Right,

        MouseButtonCount
    } MouseButtons;

    std::array<bool, KeyboardControls::KeyboardControlCount> keyboardState = {
        false
    };
    std::array<bool, MouseButtons::MouseButtonCount> mouseButtonState = {
        false
    };

    pxr::SdfPath m_FollowTargetPath;
    double m_FollowHeightOffset = 1.0;
    bool m_HadFollowTarget = false;
};

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
