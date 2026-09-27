#include "orthographic_camera.hpp"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usdGeom/camera.h>

#include "camera/keycodes.h"
#include "spdlog/spdlog.h"

RUZINO_NAMESPACE_OPEN_SCOPE

void OrthographicCamera::UpdateCameraPosition()
{
    m_CameraPos = m_Center + pxr::GfVec3d(0.0, 0.0, m_Height);
    BaseLookAt(m_CameraPos, m_Center, pxr::GfVec3d(0.0, 1.0, 0.0));
}

void OrthographicCamera::ConfigureUsdCamera()
{
    // Author the projection parameters on the rig persistence prim (this
    // camera is editor state, never a scene camera).
    if (!GetPersistencePrim().IsValid())
        return;

    auto prim = GetPersistencePrim();
    auto projAttr = prim.CreateAttribute(
        pxr::TfToken("projection"), pxr::SdfValueTypeNames->Token);
    projAttr.Set(pxr::TfToken("orthographic"));

    auto orthoSizeAttr = prim.CreateAttribute(
        pxr::TfToken("orthographicSize"), pxr::SdfValueTypeNames->Float);
    orthoSizeAttr.Set(static_cast<float>(m_OrthoSize * 2.0));

    auto clippingRangeAttr = prim.CreateAttribute(
        pxr::TfToken("clippingRange"), pxr::SdfValueTypeNames->Float2);
    clippingRangeAttr.Set(
        pxr::GfVec2f(0.1f, static_cast<float>(m_Height * 2.0f)));
}

void OrthographicCamera::MousePosUpdate(double xpos, double ypos)
{
    m_MousePosPrev = m_MousePos;
    m_MousePos = pxr::GfVec2d(xpos, ypos);

    // Middle mouse: pan in XY plane
    if (mouseButtonState[Middle]) {
        pxr::GfVec2d delta = m_MousePos - m_MousePosPrev;
        double panSpeed = m_OrthoSize * 0.003;
        m_Center +=
            pxr::GfVec3d(-delta[0] * panSpeed, delta[1] * panSpeed, 0.0);
        UpdateCameraPosition();
        m_HadInteractionLastFrame = true;
    }
}

void OrthographicCamera::MouseButtonUpdate(int button, int action, int mods)
{
    if (button == camera_keys::kMouseMiddle) {
        mouseButtonState[Middle] = (action == camera_keys::kPress);
    }
    else if (button == camera_keys::kMouseRight) {
        mouseButtonState[Right] = (action == camera_keys::kPress);
    }
}

void OrthographicCamera::MouseScrollUpdate(double xoffset, double yoffset)
{
    // Zoom: adjust orthographic view size
    double factor = 1.0 - yoffset * 0.1;
    m_OrthoSize *= factor;
    m_OrthoSize = std::max(m_OrthoSize, 0.01);
    m_OrthoSize = std::min(m_OrthoSize, 100.0);

    ConfigureUsdCamera();
    m_HadInteractionLastFrame = true;
}

void OrthographicCamera::Animate(double deltaT)
{
    m_HadInteractionLastFrame = false;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
