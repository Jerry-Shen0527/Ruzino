#include "camera/free_camera.hpp"

#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

BaseCamera::BaseCamera()
{
    // Lens defaults match the old InitializeCameraAttributes so existing
    // scenes frame identically after the /FreeCamera prim retired.
    m_Lens.SetFocalLength(50.0f);
    m_Lens.SetHorizontalAperture(20.955f);
    m_Lens.SetVerticalAperture(15.2908f);
    m_Lens.SetHorizontalApertureOffset(0.0f);
    m_Lens.SetVerticalApertureOffset(0.0f);
    m_Lens.SetClippingRange(pxr::GfRange1f(1.0f, 2000.0f));
    m_Lens.SetFStop(0.0f);
    m_Lens.SetFocusDistance(10.0f);
}

void BaseCamera::UpdateWorldToView()
{
    auto m_MatTranslatedWorldToView = pxr::GfMatrix4d(
        m_CameraRight[0],
        m_CameraUp[0],
        -m_CameraDir[0],
        0.0,
        m_CameraRight[1],
        m_CameraUp[1],
        -m_CameraDir[1],
        0.0,
        m_CameraRight[2],
        m_CameraUp[2],
        -m_CameraDir[2],
        0.0,
        0.0,
        0.0,
        0.0,
        1.0);
    m_MatWorldToView =
        (pxr::GfMatrix4d().SetIdentity().SetTranslate(-m_CameraPos) *
         m_MatTranslatedWorldToView);
}

void BaseCamera::BaseLookAt(
    pxr::GfVec3d cameraPos,
    pxr::GfVec3d cameraTarget,
    pxr::GfVec3d cameraUp)
{
    this->m_CameraPos = cameraPos;
    this->m_CameraDir = (cameraTarget - cameraPos).GetNormalized();
    this->m_CameraUp = cameraUp.GetNormalized();
    this->m_CameraRight =
        pxr::GfCross(this->m_CameraDir, this->m_CameraUp).GetNormalized();
    this->m_CameraUp =
        pxr::GfCross(this->m_CameraRight, this->m_CameraDir).GetNormalized();

    UpdateWorldToView();
}

void BaseCamera::SetPoseFromMatrix(const pxr::GfMatrix4d& cam_to_world)
{
    m_CameraPos = cam_to_world.ExtractTranslation();
    m_CameraDir = -cam_to_world.ExtractRotation().TransformDir(
        pxr::GfVec3d(0.0, 0.0, 1.0));
    m_CameraUp = cam_to_world.ExtractRotation().TransformDir(
        pxr::GfVec3d(0.0, 1.0, 0.0));
    m_CameraRight = cam_to_world.ExtractRotation().TransformDir(
        pxr::GfVec3d(1.0, 0.0, 0.0));
    UpdateWorldToView();
}

void BaseCamera::MarkInteraction()
{
    m_PendingExternalInteraction = true;
}

bool BaseCamera::ConsumePendingInteraction()
{
    bool pending = m_PendingExternalInteraction;
    m_PendingExternalInteraction = false;
    return pending;
}

void BaseCamera::BindPersistencePrim(const pxr::UsdPrim& prim)
{
    m_PersistPrim = prim;
    m_Stage = prim ? prim.GetStage() : pxr::UsdStageWeakPtr();
    m_YUp = m_Stage &&
            pxr::UsdGeomGetStageUpAxis(m_Stage) == pxr::UsdGeomTokens->y;
    LoadMoveSpeed();
}

void BaseCamera::PersistMoveSpeed() const
{
    if (!m_PersistPrim)
        return;
    pxr::UsdEditContext edit_ctx(
        m_PersistPrim.GetStage(), m_PersistPrim.GetStage()->GetRootLayer());
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("move_speed"), pxr::SdfValueTypeNames->Double)
        .Set(m_MoveSpeed);
}

void BaseCamera::LoadMoveSpeed()
{
    if (!m_PersistPrim)
        return;
    double speed = 1.0;
    if (m_PersistPrim.GetAttribute(pxr::TfToken("move_speed")).Get(&speed) &&
        speed > 0.0) {
        m_MoveSpeed = speed;
    }
}

void BaseCamera::SavePose() const
{
    PersistMoveSpeed();
}

void BaseCamera::LoadPose()
{
    LoadMoveSpeed();
}

// ---------------------------------------------------------------------------
// FirstPersonCamera
// ---------------------------------------------------------------------------

void FirstPersonCamera::KeyboardUpdate(
    int key,
    int scancode,
    int action,
    int mods)
{
    if (keyboardMap.find(key) == keyboardMap.end()) {
        return;
    }

    auto cameraKey = keyboardMap.at(key);
    if (action == camera_keys::kPress || action == camera_keys::kRepeat) {
        keyboardState[cameraKey] = true;
    }
    else {
        keyboardState[cameraKey] = false;
    }
}

void FirstPersonCamera::MousePosUpdate(double xpos, double ypos)
{
    mousePos = { double(xpos), double(ypos) };
}

void FirstPersonCamera::MouseButtonUpdate(int button, int action, int mods)
{
    if (mouseButtonMap.find(button) == mouseButtonMap.end()) {
        return;
    }

    auto cameraButton = mouseButtonMap.at(button);
    if (cameraButton == MouseButtons::Middle) {
        // Latch the gesture until release, just like orbit mode. Discard
        // motion from before the press (e.g. moving in from another panel).
        pan_drag = action == camera_keys::kPress &&
                   (mods & camera_keys::kModShift) != 0;
        mousePosPrev = mousePos;
    }
    if (action == camera_keys::kPress) {
        mouseButtonState[cameraButton] = true;
    }
    else {
        mouseButtonState[cameraButton] = false;
    }
}

void FirstPersonCamera::LookAt(
    pxr::GfVec3d cameraPos,
    pxr::GfVec3d cameraTarget,
    pxr::GfVec3d cameraUp)
{
    // Make the base method public.
    BaseLookAt(cameraPos, cameraTarget, cameraUp);
}

void FirstPersonCamera::LookTo(
    pxr::GfVec3d cameraPos,
    pxr::GfVec3d cameraDir,
    pxr::GfVec3d cameraUp)
{
    BaseLookAt(cameraPos, cameraPos + cameraDir, cameraUp);
}

std::pair<bool, pxr::GfVec3d> FirstPersonCamera::AnimateTranslation(
    double deltaT)
{
    bool cameraDirty = false;
    double moveStep = deltaT * m_MoveSpeed;
    pxr::GfVec3d cameraMoveVec(0.0);

    if (keyboardState[KeyboardControls::SpeedUp])
        moveStep *= 3.0;

    if (keyboardState[KeyboardControls::SlowDown])
        moveStep *= 0.1;

    if (keyboardState[KeyboardControls::MoveForward]) {
        cameraDirty = true;
        cameraMoveVec += m_CameraDir * moveStep;
    }

    if (keyboardState[KeyboardControls::MoveBackward]) {
        cameraDirty = true;
        cameraMoveVec += -m_CameraDir * moveStep;
    }

    if (keyboardState[KeyboardControls::MoveLeft]) {
        cameraDirty = true;
        cameraMoveVec += -m_CameraRight * moveStep;
    }

    if (keyboardState[KeyboardControls::MoveRight]) {
        cameraDirty = true;
        cameraMoveVec += m_CameraRight * moveStep;
    }

    if (keyboardState[KeyboardControls::MoveUp]) {
        cameraDirty = true;
        cameraMoveVec += m_CameraUp * moveStep;
    }

    if (keyboardState[KeyboardControls::MoveDown]) {
        cameraDirty = true;
        cameraMoveVec += -m_CameraUp * moveStep;
    }
    return std::make_pair(cameraDirty, cameraMoveVec);
}

void FirstPersonCamera::UpdateCamera(
    pxr::GfVec3d cameraMoveVec,
    pxr::GfRotation cameraRotation)
{
    m_CameraPos += cameraMoveVec;
    m_CameraDir = cameraRotation.TransformDir(m_CameraDir).GetNormalized();
    m_CameraUp = cameraRotation.TransformDir(m_CameraUp).GetNormalized();
    m_CameraRight = pxr::GfCross(m_CameraDir, m_CameraUp).GetNormalized();

    UpdateWorldToView();
}

std::pair<bool, pxr::GfRotation> FirstPersonCamera::AnimateRoll(
    pxr::GfRotation initialRotation)
{
    bool cameraDirty = false;
    pxr::GfRotation cameraRotation = initialRotation;
    if (keyboardState[KeyboardControls::RollLeft] ||
        keyboardState[KeyboardControls::RollRight]) {
        double roll = double(keyboardState[KeyboardControls::RollLeft]) *
                          -m_RotateSpeed * 2.0 +
                      double(keyboardState[KeyboardControls::RollRight]) *
                          m_RotateSpeed * 2.0;

        cameraRotation = pxr::GfRotation(m_CameraDir, roll) * cameraRotation;
        cameraDirty = true;
    }
    return std::make_pair(cameraDirty, cameraRotation);
}

void FirstPersonCamera::Animate(double deltaT)
{
    // track mouse delta
    pxr::GfVec2d mouseMove = mousePos - mousePosPrev;
    mousePosPrev = mousePos;

    bool cameraDirty = false;
    pxr::GfRotation cameraRotation = pxr::GfRotation().SetIdentity();

    pxr::GfVec3d pan(0.0);
    if (mouseButtonState[MouseButtons::Middle] &&
        (mouseMove[0] != 0 || mouseMove[1] != 0)) {
        if (pan_drag) {
            // Drag the scene with the cursor. Wheel speed also controls pan.
            pan = (mouseMove[1] * m_CameraUp - mouseMove[0] * m_CameraRight) *
                  (m_MoveSpeed * 0.005);
        }
        else {
            cameraRotation =
                pxr::GfRotation(WorldUp(), -m_RotateSpeed * mouseMove[0]);
            cameraRotation =
                pxr::GfRotation(m_CameraRight, -m_RotateSpeed * mouseMove[1]) *
                cameraRotation;
        }
        cameraDirty = true;
    }

    // handle keyboard roll next
    auto rollResult = AnimateRoll(cameraRotation);
    cameraDirty |= rollResult.first;
    cameraRotation = rollResult.second;

    // handle translation
    auto translateResult = AnimateTranslation(deltaT);
    cameraDirty |= translateResult.first;
    const pxr::GfVec3d& cameraMoveVec = translateResult.second;

    if (cameraDirty) {
        UpdateCamera(cameraMoveVec + pan, cameraRotation);
    }

    // Track interaction for event emission / camera-lock arbitration.
    m_HadInteractionLastFrame = cameraDirty || ConsumePendingInteraction();
    if (cameraDirty)
        SavePose();
}

void FirstPersonCamera::AnimateSmooth(double deltaT)
{
    if (pan_drag) {
        isMoving = false;
        Animate(deltaT);
        return;
    }
    const double c_DampeningRate = 7.5;
    double dampenWeight = exp(-c_DampeningRate * deltaT);

    pxr::GfVec2d mouseMove(0.0, 0.0);
    if (mouseButtonState[MouseButtons::Middle]) {
        if (!isMoving) {
            isMoving = true;
            mousePosPrev = mousePos;
        }

        mousePosDamp[0] =
            pxr::GfLerp(dampenWeight, mousePos[0], mousePosPrev[0]);
        mousePosDamp[1] =
            pxr::GfLerp(dampenWeight, mousePos[1], mousePosPrev[1]);

        // track mouse delta
        mouseMove = mousePosDamp - mousePosPrev;
        mousePosPrev = mousePosDamp;
    }
    else {
        isMoving = false;
    }

    bool cameraDirty = false;
    pxr::GfRotation cameraRotation;

    // handle mouse rotation first
    // this will affect the movement vectors in the world matrix, which we use
    // below
    if (mouseMove[0] != 0 || mouseMove[1] != 0) {
        double yaw = m_RotateSpeed * mouseMove[0];
        double pitch = m_RotateSpeed * mouseMove[1];

        cameraRotation =
            pxr::GfRotation(WorldUp(), -yaw) * cameraRotation;
        cameraRotation =
            pxr::GfRotation(m_CameraRight, -pitch) * cameraRotation;

        cameraDirty = true;
    }

    // handle keyboard roll next
    auto rollResult = AnimateRoll(cameraRotation);
    cameraDirty |= rollResult.first;
    cameraRotation = rollResult.second;

    // handle translation
    auto translateResult = AnimateTranslation(deltaT);
    cameraDirty |= translateResult.first;
    const pxr::GfVec3d& cameraMoveVec = translateResult.second;

    if (cameraDirty) {
        UpdateCamera(cameraMoveVec, cameraRotation);
    }

    m_HadInteractionLastFrame = cameraDirty || ConsumePendingInteraction();
    if (cameraDirty)
        SavePose();
}

void FirstPersonCamera::MouseScrollUpdate(double xoffset, double yoffset)
{
    m_MoveSpeed =
        std::clamp(m_MoveSpeed * (yoffset > 0 ? 1.05 : 1.0 / 1.05), 0.1, 500.0);
    PersistMoveSpeed();
    MarkInteraction();
}

void FirstPersonCamera::SavePose() const
{
    BaseCamera::SavePose();
    if (!m_PersistPrim)
        return;
    pxr::UsdEditContext edit_ctx(
        m_PersistPrim.GetStage(), m_PersistPrim.GetStage()->GetRootLayer());
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("rig:position"), pxr::SdfValueTypeNames->Double3)
        .Set(m_CameraPos);
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("rig:direction"), pxr::SdfValueTypeNames->Double3)
        .Set(m_CameraDir);
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("rig:up"), pxr::SdfValueTypeNames->Double3)
        .Set(m_CameraUp);
}

void FirstPersonCamera::LoadPose()
{
    BaseCamera::LoadPose();
    if (!m_PersistPrim)
        return;
    pxr::GfVec3d pos, dir, up;
    if (m_PersistPrim.GetAttribute(pxr::TfToken("rig:position")).Get(&pos) &&
        m_PersistPrim.GetAttribute(pxr::TfToken("rig:direction")).Get(&dir) &&
        m_PersistPrim.GetAttribute(pxr::TfToken("rig:up")).Get(&up)) {
        if (dir.GetLength() > 1e-6)
            LookTo(
                pos, dir, up.GetLength() > 1e-6 ? up : pxr::GfVec3d(0, 0, 1));
    }
}

// ---------------------------------------------------------------------------
// ThirdPersonCamera
// ---------------------------------------------------------------------------

void ThirdPersonCamera::KeyboardUpdate(
    int key,
    int scancode,
    int action,
    int mods)
{
    if (keyboardMap.find(key) == keyboardMap.end()) {
        return;
    }

    auto cameraKey = keyboardMap.at(key);
    if (action == camera_keys::kPress || action == camera_keys::kRepeat) {
        keyboardState[cameraKey] = true;
    }
    else {
        keyboardState[cameraKey] = false;
    }
}

void ThirdPersonCamera::MousePosUpdate(double xpos, double ypos)
{
    m_MousePos = pxr::GfVec2d(double(xpos), double(ypos));
}

void ThirdPersonCamera::MouseButtonUpdate(int button, int action, int mods)
{
    const bool pressed = (action == camera_keys::kPress);
    const bool shift_pressed = (mods & camera_keys::kModShift) != 0;

    switch (button) {
        case camera_keys::kMouseMiddle:
            // Shift + Middle: pan, Middle alone: orbit
            if (shift_pressed) {
                mouseButtonState[MouseButtons::Middle] = pressed;
                mouseButtonState[MouseButtons::Left] = false;  // Clear orbit
            }
            else {
                mouseButtonState[MouseButtons::Left] = pressed;  // Orbit
                mouseButtonState[MouseButtons::Middle] = false;  // Clear pan
            }
            break;
        case camera_keys::kMouseRight:
            mouseButtonState[MouseButtons::Right] = pressed;
            break;
        default: break;
    }
}

void ThirdPersonCamera::MouseScrollUpdate(double xoffset, double yoffset)
{
    if (yoffset == 0.0)
        return;
    const double scrollFactor = 1.15f;
    double oldDistance = m_Distance;
    m_Distance = std::clamp(
        m_Distance * (yoffset < 0 ? scrollFactor : 1.0f / scrollFactor),
        m_MinDistance,
        m_MaxDistance);

    // If distance changed, update position
    if (oldDistance != m_Distance) {
        UpdatePoseFromSpherical();
        SavePose();
        MarkInteraction();
    }
}

void ThirdPersonCamera::JoystickUpdate(int axis, double value)
{
    switch (axis) {
        case camera_keys::GamepadAxisRightX: m_DeltaYaw = value; break;
        case camera_keys::GamepadAxisRightY: m_DeltaPitch = value; break;
        default: break;
    }
}

void ThirdPersonCamera::JoystickButtonUpdate(int button, bool pressed)
{
    switch (button) {
        case camera_keys::GamepadButtonB:
            if (pressed)
                m_DeltaDistance -= 1;
            break;
        case camera_keys::GamepadButtonA:
            if (pressed)
                m_DeltaDistance += 1;
            break;
        default: break;
    }
}

void ThirdPersonCamera::SetRotation(double yaw, double pitch)
{
    m_Yaw = yaw;
    m_Pitch = pitch;
}

void ThirdPersonCamera::SetCameraStateFromMatrix(
    const pxr::GfVec3d& position,
    const pxr::GfVec3d& direction,
    const pxr::GfVec3d& up)
{
    // Compute the target position that would be "distance" units in front
    // This allows us to use BaseLookAt while preserving the exact orientation
    pxr::GfVec3d implicit_target = position + direction * m_Distance;

    pxr::GfVec3d protected_up = up;
    if (std::abs(pxr::GfDot(direction, up)) > 0.9999) {
        protected_up = std::abs(direction[0]) < 0.9
                           ? pxr::GfVec3d(1, 0, 0)
                           : pxr::GfVec3d(0, 1, 0);
    }

    // Use BaseLookAt to set all internal vectors properly
    BaseLookAt(position, implicit_target, protected_up);

    // Rebuild the spherical state so the next Animate() reproduces this
    // exact pose instead of snapping back to the previous orbit angles.
    ResyncSphericalFromPose();
    SavePose();
    MarkInteraction();
}

void ThirdPersonCamera::SetView(const pxr::GfFrustum& view)
{
    m_ProjectionMatrix = view.ComputeProjectionMatrix();
    m_InverseProjectionMatrix = m_ProjectionMatrix.GetInverse();
    auto viewport = view.GetWindow();
    m_ViewportSize = viewport.GetSize();
}

bool ThirdPersonCamera::AnimateFollowTarget(double deltaT)
{
    if (m_FollowTargetPath.IsEmpty())
        return false;

    auto stage = GetStage();
    if (!stage)
        return false;
    auto prim = stage->GetPrimAtPath(m_FollowTargetPath);
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>()) {
        m_HadFollowTarget = false;
        return false;
    }

    pxr::UsdGeomXformCache xform_cache;
    pxr::GfVec3d target =
        xform_cache.GetLocalToWorldTransform(prim).ExtractTranslation();
    target += WorldUp() * m_FollowHeightOffset;

    if (!m_HadFollowTarget) {
        // Snap on (re)acquire instead of swooping across the scene.
        m_TargetPos = target;
        m_HadFollowTarget = true;
        return true;
    }

    // Exponential follow: stiff enough to keep a walking character framed,
    // soft enough to swallow the gait bob.
    const double alpha = 1.0 - std::exp(-8.0 * deltaT);
    pxr::GfVec3d delta = (target - m_TargetPos) * alpha;
    if (delta.GetLength() > 1e-9) {
        m_TargetPos += delta;
        return true;
    }
    return false;
}

bool ThirdPersonCamera::AnimateOrbit(double deltaT)
{
    bool hasInteraction = false;

    if (mouseButtonState[MouseButtons::Left]) {
        pxr::GfVec2d mouseMove = m_MousePos - m_MousePosPrev;
        if (mouseMove[0] != 0.0 || mouseMove[1] != 0.0) {
            double rotateSpeed = m_RotateSpeed * 0.2;

            m_Yaw -= rotateSpeed * mouseMove[0];
            m_Pitch += rotateSpeed * mouseMove[1];
            hasInteraction = true;
        }
    }

    const double ORBIT_SENSITIVITY = 1.5f;
    const double ZOOM_SENSITIVITY = 40.f;

    if (m_DeltaDistance != 0.0) {
        m_Distance += ZOOM_SENSITIVITY * deltaT * m_DeltaDistance;
        hasInteraction = true;
    }
    if (m_DeltaYaw != 0.0) {
        m_Yaw += ORBIT_SENSITIVITY * deltaT * m_DeltaYaw;
        hasInteraction = true;
    }
    if (m_DeltaPitch != 0.0) {
        m_Pitch += ORBIT_SENSITIVITY * deltaT * m_DeltaPitch;
        hasInteraction = true;
    }

    m_Distance = std::clamp(m_Distance, m_MinDistance, m_MaxDistance);

    // Limit pitch to avoid gimbal lock at exact top/bottom (±90°)
    // Leave small margin to prevent camera flipping
    const double PITCH_LIMIT =
        M_PI / 2.0 * 0.98;  // ~88.2°, leaves margin before gimbal lock
    m_Pitch = std::clamp(m_Pitch, -PITCH_LIMIT, PITCH_LIMIT);

    // Normalize yaw to keep it sane (pitch is already clamped)
    if (m_Yaw > M_PI)
        m_Yaw -= 2 * M_PI;
    if (m_Yaw < -M_PI)
        m_Yaw += 2 * M_PI;

    m_DeltaDistance = 0;
    m_DeltaYaw = 0;
    m_DeltaPitch = 0;

    return hasInteraction;
}

bool ThirdPersonCamera::AnimateTranslation(const pxr::GfMatrix3d& viewMatrix)
{
    // If the view parameters have never been set, we can't translate
    if (m_ViewportSize[0] <= 0.0 || m_ViewportSize[1] <= 0.0)
        return false;

    if (m_MousePos == m_MousePosPrev)
        return false;

    if (mouseButtonState[MouseButtons::Middle]) {
        pxr::GfVec2d mouseDelta(
            m_MousePos[0] - m_MousePosPrev[0],
            m_MousePos[1] - m_MousePosPrev[1]);

        // Scale factor based on distance
        double pixelToWorld = m_Distance * 0.002;

        // Pan the target position inversely to mouse movement
        m_TargetPos -= mouseDelta[0] * pixelToWorld * m_CameraRight;
        m_TargetPos += mouseDelta[1] * pixelToWorld * m_CameraUp;
        return true;
    }
    return false;
}

// The horizontal basis is (+X,+Y) for Z-up and (+X,-Z) for Y-up.
// Keep this inverse paired with CartesianToSpherical and camera-lock resync.
static pxr::GfVec3d orbit_offset(double yaw, double pitch, bool y_up)
{
    const double x = std::cos(pitch) * std::cos(yaw);
    const double y = std::cos(pitch) * std::sin(yaw);
    const double z = std::sin(pitch);
    return y_up ? pxr::GfVec3d(x, z, -y) : pxr::GfVec3d(x, y, z);
}

void ThirdPersonCamera::UpdatePoseFromSpherical()
{
    auto offset = orbit_offset(m_Yaw, m_Pitch, IsYUp());
    m_CameraPos = m_TargetPos + offset * m_Distance;
    m_CameraDir = -offset;

    auto world_up = WorldUp();
    if (cos(m_Pitch) < 0)
        world_up = -world_up;
    if (std::abs(std::cos(m_Pitch)) < 0.02)
        world_up = orbit_offset(m_Yaw + M_PI / 2, 0, IsYUp());

    m_CameraRight = pxr::GfCross(m_CameraDir, world_up).GetNormalized();
    m_CameraUp = pxr::GfCross(m_CameraRight, m_CameraDir).GetNormalized();

    UpdateWorldToView();
}

void ThirdPersonCamera::Animate(double deltaT)
{
    // Follow-target motion updates the orbit center silently (no state save
    // churn); the actual interaction flag stays user-input-only below.
    AnimateFollowTarget(deltaT);

    bool hasInteraction = AnimateOrbit(deltaT);

    UpdatePoseFromSpherical();

    // Apply pan translation
    hasInteraction |= AnimateTranslation(pxr::GfMatrix3d(1.0));

    // Recalculate position after the target may have moved
    UpdatePoseFromSpherical();

    // Track interaction for event emission / camera-lock arbitration.
    m_HadInteractionLastFrame = hasInteraction || ConsumePendingInteraction();

    // Persist the spherical state only on user interaction.
    if (hasInteraction) {
        SavePose();
    }

    m_MousePosPrev = m_MousePos;
}

void ThirdPersonCamera::LookAt(
    pxr::GfVec3d cameraPos,
    pxr::GfVec3d cameraTarget)
{
    pxr::GfVec3d cameraToTarget = cameraTarget - cameraPos;
    pxr::GfVec3d offset = -cameraToTarget;

    double azimuth, elevation, dirLength;
    CartesianToSpherical(offset, azimuth, elevation, dirLength);

    SetTargetPosition(cameraTarget);
    SetDistance(dirLength);
    SetRotation(azimuth, elevation);

    UpdatePoseFromSpherical();
}

void ThirdPersonCamera::LookTo(
    pxr::GfVec3d cameraPos,
    pxr::GfVec3d cameraDir,
    std::optional<double> targetDistance)
{
    double azimuth, elevation, dirLength;
    CartesianToSpherical(-cameraDir, azimuth, elevation, dirLength);
    cameraDir /= dirLength;

    double const distance = targetDistance.value_or(GetDistance());
    SetTargetPosition(cameraPos + cameraDir * distance);
    SetDistance(distance);
    SetRotation(azimuth, elevation);

    UpdatePoseFromSpherical();
    SavePose();
}

void ThirdPersonCamera::CartesianToSpherical(
    const pxr::GfVec3d& cartesian,
    double& azimuth,
    double& elevation,
    double& length)
{
    length = cartesian.GetLength();
    if (length < 1e-6) {
        azimuth = 0.0;
        elevation = 0.0;
        return;
    }
    const double vertical = IsYUp() ? cartesian[1] : cartesian[2];
    elevation = std::asin(std::clamp(vertical / length, -1.0, 1.0));
    azimuth = std::atan2(IsYUp() ? -cartesian[2] : cartesian[1], cartesian[0]);
}

void ThirdPersonCamera::ResyncSphericalFromPose()
{
    pxr::GfVec3d dir = GetDir();
    if (dir.GetLength() < 1e-6)
        return;

    // offset direction (target -> camera) = -Dir
    double yaw, pitch, length;
    CartesianToSpherical(-dir, yaw, pitch, length);

    // The orbit model cannot represent |pitch| beyond its gimbal-lock
    // limit (same clamp as AnimateOrbit). Clamp FIRST and derive the
    // target from the clamped offset so the CURRENT POSITION survives the
    // next Animate exactly — only the view direction tilts by the
    // clamping delta (unavoidable for near-pole poses in an orbit model;
    // a position jump would be far more visible).
    const double kPitchLimit = M_PI / 2.0 * 0.98;
    pitch = std::clamp(pitch, -kPitchLimit, kPitchLimit);
    const auto clampedOffset = orbit_offset(yaw, pitch, IsYUp());

    SetTargetPosition(GetPosition() - clampedOffset * m_Distance);
    SetRotation(yaw, pitch);
}

void ThirdPersonCamera::SavePose() const
{
    BaseCamera::SavePose();
    if (!m_PersistPrim)
        return;

    // Use UsdEditContext to ensure we write to root layer, not session layer
    pxr::UsdEditContext edit_ctx(
        m_PersistPrim.GetStage(), m_PersistPrim.GetStage()->GetRootLayer());

    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("third_person:target"),
            pxr::SdfValueTypeNames->Double3)
        .Set(m_TargetPos);
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("third_person:distance"),
            pxr::SdfValueTypeNames->Double)
        .Set(m_Distance);
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("third_person:yaw"), pxr::SdfValueTypeNames->Double)
        .Set(m_Yaw);
    m_PersistPrim
        .CreateAttribute(
            pxr::TfToken("third_person:pitch"), pxr::SdfValueTypeNames->Double)
        .Set(m_Pitch);
}

void ThirdPersonCamera::LoadPose()
{
    BaseCamera::LoadPose();
    if (!m_PersistPrim)
        return;

    auto targetAttr =
        m_PersistPrim.GetAttribute(pxr::TfToken("third_person:target"));
    auto distanceAttr =
        m_PersistPrim.GetAttribute(pxr::TfToken("third_person:distance"));
    auto yawAttr = m_PersistPrim.GetAttribute(pxr::TfToken("third_person:yaw"));
    auto pitchAttr =
        m_PersistPrim.GetAttribute(pxr::TfToken("third_person:pitch"));

    if (targetAttr && distanceAttr && yawAttr && pitchAttr) {
        targetAttr.Get(&m_TargetPos);
        distanceAttr.Get(&m_Distance);
        yawAttr.Get(&m_Yaw);
        pitchAttr.Get(&m_Pitch);

        // Ensure distance is valid
        if (m_Distance < 0.1) {
            m_Distance = 10.0;
        }

        UpdatePoseFromSpherical();
    }
}

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
