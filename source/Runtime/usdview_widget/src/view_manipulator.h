#pragma once

#include <cmath>
#include <utility>

#include "GUI/ImGuizmo.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/matrix4f.h"

RUZINO_NAMESPACE_OPEN_SCOPE

inline bool draw_view_cube(
    pxr::GfMatrix4d& view,
    bool y_up,
    float distance,
    ImVec2 position,
    ImVec2 size)
{
    using namespace pxr;

    // ViewManipulate orbits Y. Convert only Z-up stages.
    const auto gizmo_to_world = y_up ? GfMatrix4d(1.0) : GfMatrix4d(
        1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1);
    GfMatrix4f gizmo_view(gizmo_to_world * view);
    auto& colors = ImGuizmo::GetStyle().Colors;
    if (!y_up)
        std::swap(colors[ImGuizmo::DIRECTION_Y], colors[ImGuizmo::DIRECTION_Z]);
    ImGuizmo::ViewManipulate(gizmo_view.GetArray(), distance, position, size, 0);
    if (!y_up)
        std::swap(colors[ImGuizmo::DIRECTION_Y], colors[ImGuizmo::DIRECTION_Z]);
    if (!ImGuizmo::IsUsingViewManipulate()) {
        return false;
    }

    auto updated_view = gizmo_to_world.GetTranspose() * GfMatrix4d(gizmo_view);
    auto backward = updated_view.GetTranspose().GetRow3(2);
    const int vertical = y_up ? 1 : 2;
    constexpr double max_vertical = 0.98;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        std::abs(backward[vertical]) > max_vertical) {
        // Limit free orbit while allowing the snap animation to reach a pole.
        const auto camera = view.GetInverse();
        const auto target = camera.ExtractTranslation() -
                            camera.GetRow3(2) * distance;
        auto horizontal = backward;
        horizontal[vertical] = 0;
        const auto up = GfVec3d::Axis(vertical);
        if (horizontal.GetLengthSq() <= 1e-6) {
            horizontal = GfCross(camera.GetRow3(0), up);
        }
        backward = horizontal.GetNormalized() *
                       std::sqrt(1 - max_vertical * max_vertical) +
                   up * std::copysign(max_vertical, backward[vertical]);
        updated_view.SetLookAt(target + backward * distance, target, up);
    }
    view = updated_view;
    return true;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
