#pragma once

#include <cmath>
#include <utility>

#include "GUI/ImGuizmo.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/matrix4f.h"

RUZINO_NAMESPACE_OPEN_SCOPE

inline bool draw_z_up_view_cube(
    pxr::GfMatrix4d& view,
    float distance,
    ImVec2 position,
    ImVec2 size)
{
    using namespace pxr;

    // The camera rig orbits Z. ViewManipulate orbits Y. Transform world
    // coordinates on entry and restore them before updating the camera.
    const GfMatrix4d gizmo_to_world(
        1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1);
    GfMatrix4f gizmo_view(gizmo_to_world * view);
    auto& colors = ImGuizmo::GetStyle().Colors;
    std::swap(colors[ImGuizmo::DIRECTION_Y], colors[ImGuizmo::DIRECTION_Z]);
    ImGuizmo::ViewManipulate(gizmo_view.GetArray(), distance, position, size, 0);
    std::swap(colors[ImGuizmo::DIRECTION_Y], colors[ImGuizmo::DIRECTION_Z]);
    if (!ImGuizmo::IsUsingViewManipulate()) {
        return false;
    }

    auto updated_view = gizmo_to_world.GetTranspose() * GfMatrix4d(gizmo_view);
    auto backward = updated_view.GetTranspose().GetRow3(2);
    constexpr double max_z = 0.98;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        std::abs(backward[2]) > max_z) {
        // Limit free orbit while allowing the snap animation to reach a pole.
        const auto camera = view.GetInverse();
        const auto target = camera.ExtractTranslation() -
                            camera.GetRow3(2) * distance;
        auto horizontal = GfVec3d(backward[0], backward[1], 0);
        const GfVec3d up(0, 0, 1);
        if (horizontal.GetLengthSq() <= 1e-6) {
            horizontal = GfCross(camera.GetRow3(0), up);
        }
        backward = horizontal.GetNormalized() * std::sqrt(1 - max_z * max_z) +
                   up * std::copysign(max_z, backward[2]);
        updated_view.SetLookAt(target + backward * distance, target, up);
    }
    view = updated_view;
    return true;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
