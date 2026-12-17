#include <pxr/usd/usdGeom/pointInstancer.h>
#include "RHI/interaction_trace.hpp"
#include <pxr/usd/usdGeom/points.h>

#include <cinttypes>
#include <cfloat>

#include "RHI/shaderCompiler.h"
#define IMGUI_DEFINE_MATH_OPERATORS

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <future>
#include <map>
#include <vector>

#include "GUI/ImGuiFileDialog.h"
#include "GUI/viewport_events.h"
#include "GUI/window.h"
#include "imgui.h"
#include "imgui_stdlib.h"
#include "pxr/base/gf/math.h"
#include "pxr/base/gf/matrix4f.h"
#include "pxr/base/gf/rotation.h"
#include "pxr/base/vt/typeHeaders.h"
#include "pxr/base/vt/visitValue.h"
#include "pxr/usd/usd/attribute.h"
#include "pxr/usd/usd/prim.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usdGeom/xformOp.h"
#include "pxr/usd/usdLux/domeLight.h"
#include "pxr/usd/usdShade/material.h"
#include "pxr/usd/usdShade/materialBindingAPI.h"
#include "stage/stage.hpp"
#include "widgets/animation/animation_keys.h"
#include "widgets/usdtree/usd_fileviewer.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace {
bool is_material_prim(const pxr::UsdPrim& prim)
{
    return prim.IsA<pxr::UsdShadeMaterial>();
}

bool is_geometry_prim(const pxr::UsdPrim& prim)
{
    return prim.IsA<pxr::UsdGeomMesh>() || prim.IsA<pxr::UsdGeomPoints>() ||
           prim.IsA<pxr::UsdGeomSphere>() || prim.IsA<pxr::UsdGeomCube>() ||
           prim.IsA<pxr::UsdGeomCylinder>() ||
           prim.IsA<pxr::UsdGeomPointInstancer>();
}

bool draw_property_label(const std::string& label)
{
    const float width = ImGui::GetContentRegionAvail().x;
    const bool truncated = ImGui::CalcTextSize(label.c_str()).x > width;
    ImGui::AlignTextToFramePadding();
    if (truncated) {
        const char* end = label.data();
        const float text_width =
            std::max(0.0f, width - ImGui::CalcTextSize("…").x);
        ImGui::GetFont()->CalcTextSizeA(
            ImGui::GetFontSize(),
            text_width,
            0.0f,
            label.data(),
            label.data() + label.size(),
            &end);
        const auto shortened = std::string(label.data(), end) + "…";
        ImGui::TextUnformatted(shortened.c_str());
    }
    else {
        ImGui::TextUnformatted(label.c_str());
    }
    return ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal);
}

// Update the shared selection and broadcast the "prim_selected" event.
// Shared by both panels: tree clicks and Inspector relationship navigation.
void select_prim(
    Window* window,
    StagePanelsState& state,
    const pxr::SdfPath& path)
{
    if (state.selected != path) {
        RZ_UI_EVENT("ui.select", "{}", path.GetText());
        state.selected = path;
        if (window) {
            window->events().emit_any("prim_selected", state.selected);
        }
    }
}

}  // namespace

namespace sun_ui {

bool set_dome_shader(
    const pxr::UsdPrim& dome,
    const std::string& path,
    pxr::UsdTimeCode time)
{
    const pxr::TfToken input("inputs:shader_path");
    auto attr = dome.GetAttribute(input);
    if (!attr) {
        // Legacy scenes only have shader_path. Upgrade on the first edit,
        // without removing opinions from other layers or losing keyframes.
        const auto old = dome.GetAttribute(pxr::TfToken("shader_path"));
        attr = dome.CreateAttribute(input, pxr::SdfValueTypeNames->String, false);
        if (!attr)
            return false;
        if (old) {
            std::string value;
            if (old.Get(&value) && !attr.Set(value))
                return false;
            std::vector<double> samples;
            old.GetTimeSamples(&samples);
            for (double sample : samples) {
                if (!old.Get(&value, sample) || !attr.Set(value, sample))
                    return false;
            }
        }
    }
    return attr.Set(path, time);
}

pxr::GfVec3f direction_from_elevation_azimuth(
    float elevation_deg,
    float azimuth_deg)
{
    const float elev = pxr::GfDegreesToRadians(elevation_deg);
    const float az = pxr::GfDegreesToRadians(azimuth_deg);
    return pxr::GfVec3f(
        std::cos(elev) * std::cos(az),
        std::sin(elev),
        std::cos(elev) * std::sin(az));
}

void elevation_azimuth_from_direction(
    const pxr::GfVec3f& dir,
    float& elevation_deg,
    float& azimuth_deg)
{
    float len = dir.GetLength();
    if (len < 1e-6f) {
        // Degenerate direction: report zenith (matches the slider clamps).
        elevation_deg = 90.0f;
        azimuth_deg = 0.0f;
        return;
    }
    const float y = pxr::GfClamp(dir[1] / len, -1.0f, 1.0f);
    elevation_deg = std::asin(y) * (180.0f / M_PI);
    azimuth_deg = std::atan2(dir[2] / len, dir[0] / len) * (180.0f / M_PI);
}

}  // namespace sun_ui

namespace {

// ---------------------------------------------------------------------------
// Inspector extensibility: custom per-attribute controls.
//
// The generic attribute grid covers common types; attributes whose editing
// deserves a domain-specific control (the sky rig's sunDirection becomes
// elevation/azimuth sliders) register here instead of growing more inline
// special cases. Keyed on the attribute's namespace-stripped name; a hook
// returns false to fall through to the generic control.
// ---------------------------------------------------------------------------

using AttrControlFn = bool (*)(
    const pxr::UsdPrim& prim,
    pxr::UsdAttribute& attr,
    const pxr::VtValue& v,
    const pxr::UsdTimeCode& write_time);

bool draw_sun_direction_control(
    const pxr::UsdPrim& prim,
    pxr::UsdAttribute& attr,
    const pxr::VtValue& v,
    const pxr::UsdTimeCode& write_time)
{
    // Polar controls only make sense on the dome-light family — i.e. the
    // HosekWilkieSky rig (a DomeLight-derived schema). The attribute name
    // match already got us here; the IsA check keeps false positives
    // (unrelated sunDirection attrs) on the generic control.
    if (!prim.IsA<pxr::UsdLuxDomeLight>()) {
        return false;
    }

    pxr::GfVec3f dir(0.5f, 0.7f, 0.5f);
    if (v.IsHolding<pxr::GfVec3f>()) {
        dir = v.Get<pxr::GfVec3f>();
    }
    else if (v.IsHolding<pxr::GfVec3d>()) {
        const pxr::GfVec3d d = v.Get<pxr::GfVec3d>();
        dir = pxr::GfVec3f(
            static_cast<float>(d[0]),
            static_cast<float>(d[1]),
            static_cast<float>(d[2]));
    }

    float elevation_deg, azimuth_deg;
    sun_ui::elevation_azimuth_from_direction(dir, elevation_deg, azimuth_deg);

    // SliderAngle works in radians internally; degrees live at the
    // sun_ui boundary only.
    constexpr float kRadToDeg = 180.0f / static_cast<float>(M_PI);
    float elev_rad = pxr::GfDegreesToRadians(elevation_deg);
    float az_rad = pxr::GfDegreesToRadians(azimuth_deg);

    // Two half-width sliders (the caller's SetNextItemWidth(-1) is
    // consumed by the first one).
    const float half =
        std::max(ImGui::CalcItemWidth() * 0.5f - 4.0f, 60.0f);
    ImGui::PushItemWidth(half);
    bool changed = false;
    if (ImGui::SliderAngle(
            "##sun_elevation", &elev_rad, 0.0f, 90.0f, "elev %.1f deg")) {
        changed = true;
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::SliderAngle(
            "##sun_azimuth", &az_rad, -180.0f, 180.0f, "azim %.1f deg")) {
        changed = true;
    }
    ImGui::PopItemWidth();

    // Raw XYZ stays available below the polar sliders for exact input;
    // when the polar sliders moved it starts from their direction so one
    // write path serves both controls.
    pxr::GfVec3f edited = changed
        ? sun_ui::direction_from_elevation_azimuth(
              elev_rad * kRadToDeg, az_rad * kRadToDeg)
        : dir;
    float xyz[3] = { edited[0], edited[1], edited[2] };
    ImGui::SetNextItemWidth(-1);
    if (ImGui::DragFloat3(
            "##sun_raw", xyz, 0.005f, -1.0f, 1.0f, "%.3f", 0)) {
        changed = true;
    }

    if (changed) {
        float len =
            std::sqrt(xyz[0] * xyz[0] + xyz[1] * xyz[1] + xyz[2] * xyz[2]);
        if (len >= 1e-6f) {
            RZ_UI_EVENT("ui.sun_direction", "{} xyz=({:.4f},{:.4f},{:.4f})",
                        attr.GetPath().GetText(), xyz[0] / len, xyz[1] / len,
                        xyz[2] / len);
            attr.Set(
                pxr::GfVec3f(xyz[0] / len, xyz[1] / len, xyz[2] / len),
                write_time);
        }
        // A zero-length direction is not authorable; consumed regardless.
    }
    return true;
}

const std::map<std::string, AttrControlFn>& custom_attribute_controls()
{
    static const std::map<std::string, AttrControlFn> controls = {
        { "sunDirection", &draw_sun_direction_control },
    };
    return controls;
}

// Cached callables-directory listing for the shader_path combo. Scanning
// the filesystem every frame while the row is visible was the old cost;
// now the listing refreshes only when the directory's mtime moves (file
// added/removed — content edits keep the same name).
std::vector<std::string> cached_callable_filenames()
{
    namespace fs = std::filesystem;
    static std::vector<std::string> cached;
    static fs::file_time_type cached_mtime{};
    static bool cache_valid = false;

    const fs::path shader_dir =
        SlangShaderCompiler::get_shader_dir(ShaderDirType::Renderer) /
        "callables";

    std::error_code ec;
    if (!fs::is_directory(shader_dir, ec)) {
        return {};
    }
    const auto mtime = fs::last_write_time(shader_dir, ec);
    if (ec) {
        return {};
    }
    if (cache_valid && mtime == cached_mtime) {
        return cached;
    }

    std::vector<std::string> names;
    try {
        for (const auto& entry : fs::directory_iterator(shader_dir)) {
            if (entry.is_regular_file() &&
                entry.path().extension() == ".slang") {
                names.push_back(entry.path().filename().string());
            }
        }
    }
    catch (...) {
        // Filesystem errors leave the previous cache in place.
        return cache_valid ? cached : std::vector<std::string>{};
    }
    std::sort(names.begin(), names.end());

    cached = std::move(names);
    cached_mtime = mtime;
    cache_valid = true;
    return cached;
}

}  // namespace

// Macro for creating drag float component controls (X/Y/Z). While the drag
// is held, active_flag is set — the Transform panel freezes its editing base
// for the duration of the gesture (see TransformEditState).
#define DRAG_FLOAT_COMPONENT(                                                \
    label, var, index, modified_flag, deactivated_flag, active_flag)         \
    ImGui::Text(label ":");                                                  \
    ImGui::SameLine();                                                       \
    if (ImGui::DragFloat("##" label, &var, 0.1f, -1000.f, 1000.f, "%.2f")) { \
        modified_flag = true;                                                \
    }                                                                        \
    deactivated_flag |= ImGui::IsItemDeactivatedAfterEdit();                 \
    active_flag |= ImGui::IsItemActive();                                    \
    ImGui::SameLine();

// Macro for creating rotation component controls with custom range
#define DRAG_ROT_COMPONENT(                                           \
    label,                                                            \
    var,                                                              \
    index,                                                            \
    eulerVec,                                                         \
    modified_flag,                                                    \
    deactivated_flag,                                                 \
    active_flag,                                                      \
    min_val,                                                          \
    max_val)                                                          \
    ImGui::Text(label ":");                                           \
    ImGui::SameLine();                                                \
    if (ImGui::DragFloat(                                             \
            "##rot_" label, &var, 1.0f, min_val, max_val, "%.1f°")) { \
        eulerVec[index] = var;                                        \
        modified_flag = true;                                         \
    }                                                                 \
    deactivated_flag |= ImGui::IsItemDeactivatedAfterEdit();          \
    active_flag |= ImGui::IsItemActive();                             \
    ImGui::SameLine();

// Macro for creating scale component controls
#define DRAG_SCALE_COMPONENT(                                        \
    label, var, scaleVec, index, modified_flag, deactivated_flag,   \
    active_flag)                                                     \
    ImGui::Text(label ":");                                          \
    ImGui::SameLine();                                               \
    if (ImGui::DragFloat(                                            \
            "##scale_" label, &var, 0.01f, 0.001f, 100.f, "%.3f")) { \
        scaleVec[index] = var;                                       \
        modified_flag = true;                                        \
    }                                                                \
    deactivated_flag |= ImGui::IsItemDeactivatedAfterEdit();         \
    active_flag |= ImGui::IsItemActive();                            \
    ImGui::SameLine();

// Macro for simple scalar attribute handling
#define HANDLE_SCALAR_ATTR(Type, ImGuiFunc, ...)         \
    else if (v.IsHolding<Type>())                        \
    {                                                    \
        Type value = v.Get<Type>();                      \
        if (ImGuiFunc("##value", &value, __VA_ARGS__)) { \
            attr.Set(value, write_time);                             \
        }                                                \
    }

// Macro for DragScalar types
#define HANDLE_DRAGSCALAR_ATTR(Type, DataType)                      \
    else if (v.IsHolding<Type>())                                   \
    {                                                               \
        Type value = v.Get<Type>();                                 \
        if (ImGui::DragScalar("##value", DataType, &value, 1.0f)) { \
            attr.Set(value, write_time);                                        \
        }                                                           \
    }

// Macro for vector attribute handling with optional color editing
#define HANDLE_VEC_ATTR(Type, dim)                                   \
    else if (v.IsHolding<Type>())                                    \
    {                                                                \
        Type value = v.Get<Type>();                                  \
        if (ImGui::DragFloat##dim("##value", value.data(), 0.01f)) { \
            attr.Set(value, write_time);                                         \
        }                                                            \
    }

// Macro for vector attribute with color support
#define HANDLE_VEC_ATTR_COLOR(Type, dim)                                 \
    else if (v.IsHolding<Type>())                                        \
    {                                                                    \
        Type value = v.Get<Type>();                                      \
        if (attrName.find("color") != std::string::npos ||               \
            attrName.find("Color") != std::string::npos) {               \
            if (ImGui::ColorEdit##dim("##value", value.data())) {        \
                attr.Set(value, write_time);                                         \
            }                                                            \
        }                                                                \
        else {                                                           \
            if (ImGui::DragFloat##dim("##value", value.data(), 0.01f)) { \
                attr.Set(value, write_time);                                         \
            }                                                            \
        }                                                                \
    }

// Macro for double vector attribute handling with float conversion
#define HANDLE_VECD_ATTR(Type, dim)                         \
    else if (v.IsHolding<Type>())                           \
    {                                                       \
        Type value = v.Get<Type>();                         \
        float tmp[dim];                                     \
        for (int i = 0; i < dim; ++i)                       \
            tmp[i] = static_cast<float>(value[i]);          \
        if (ImGui::DragFloat##dim("##value", tmp, 0.01f)) { \
            for (int i = 0; i < dim; ++i)                   \
                value[i] = static_cast<double>(tmp[i]);     \
            attr.Set(value, write_time);                                \
        }                                                   \
    }

// Macro for double vector attribute with color support
#define HANDLE_VECD_ATTR_COLOR(Type, dim)                           \
    else if (v.IsHolding<Type>())                                   \
    {                                                               \
        Type value = v.Get<Type>();                                 \
        float tmp[dim];                                             \
        for (int i = 0; i < dim; ++i)                               \
            tmp[i] = static_cast<float>(value[i]);                  \
        bool changed = false;                                       \
        if (attrName.find("color") != std::string::npos ||          \
            attrName.find("Color") != std::string::npos) {          \
            changed = ImGui::ColorEdit##dim("##value", tmp);        \
        }                                                           \
        else {                                                      \
            changed = ImGui::DragFloat##dim("##value", tmp, 0.01f); \
        }                                                           \
        if (changed) {                                              \
            for (int i = 0; i < dim; ++i)                           \
                value[i] = static_cast<double>(tmp[i]);             \
            attr.Set(value, write_time);                                        \
        }                                                           \
    }

// Macro for integer vector attribute handling
#define HANDLE_VECI_ATTR(Type, dim)                         \
    else if (v.IsHolding<Type>())                           \
    {                                                       \
        Type value = v.Get<Type>();                         \
        if (ImGui::DragInt##dim("##value", value.data())) { \
            attr.Set(value, write_time);                                \
        }                                                   \
    }

// Macro for array preview display - scalar types
#define PREVIEW_SCALAR_ARRAY(ArrType, format)                               \
    else if (v.IsHolding<ArrType>())                                        \
    {                                                                       \
        auto arr = v.Get<ArrType>();                                        \
        for (size_t i = 0; i < previewCount; ++i) {                         \
            ImGui::Text(format, i, arr[i]);                                 \
        }                                                                   \
        if (hasMore) {                                                      \
            ImGui::TextDisabled(                                            \
                "... (%zu elements omitted) ...", arraySize - 6);           \
            for (size_t i = arraySize - previewCount; i < arraySize; ++i) { \
                ImGui::Text(format, i, arr[i]);                             \
            }                                                               \
        }                                                                   \
    }

// Macro for array preview display - Vec2 types
#define PREVIEW_VEC2_ARRAY(ArrType)                                          \
    else if (v.IsHolding<ArrType>())                                         \
    {                                                                        \
        auto arr = v.Get<ArrType>();                                         \
        for (size_t i = 0; i < previewCount; ++i) {                          \
            ImGui::Text("[%zu]: (%.3f, %.3f)", i, arr[i][0], arr[i][1]);     \
        }                                                                    \
        if (hasMore) {                                                       \
            ImGui::TextDisabled(                                             \
                "... (%zu elements omitted) ...", arraySize - 6);            \
            for (size_t i = arraySize - previewCount; i < arraySize; ++i) {  \
                ImGui::Text("[%zu]: (%.3f, %.3f)", i, arr[i][0], arr[i][1]); \
            }                                                                \
        }                                                                    \
    }

// Macro for array preview display - Vec3 types
#define PREVIEW_VEC3_ARRAY(ArrType)                                         \
    else if (v.IsHolding<ArrType>())                                        \
    {                                                                       \
        auto arr = v.Get<ArrType>();                                        \
        for (size_t i = 0; i < previewCount; ++i) {                         \
            ImGui::Text(                                                    \
                "[%zu]: (%.3f, %.3f, %.3f)",                                \
                i,                                                          \
                arr[i][0],                                                  \
                arr[i][1],                                                  \
                arr[i][2]);                                                 \
        }                                                                   \
        if (hasMore) {                                                      \
            ImGui::TextDisabled(                                            \
                "... (%zu elements omitted) ...", arraySize - 6);           \
            for (size_t i = arraySize - previewCount; i < arraySize; ++i) { \
                ImGui::Text(                                                \
                    "[%zu]: (%.3f, %.3f, %.3f)",                            \
                    i,                                                      \
                    arr[i][0],                                              \
                    arr[i][1],                                              \
                    arr[i][2]);                                             \
            }                                                               \
        }                                                                   \
    }

// Macro for array preview display - Vec4 types
#define PREVIEW_VEC4_ARRAY(ArrType)                                         \
    else if (v.IsHolding<ArrType>())                                        \
    {                                                                       \
        auto arr = v.Get<ArrType>();                                        \
        for (size_t i = 0; i < previewCount; ++i) {                         \
            ImGui::Text(                                                    \
                "[%zu]: (%.3f, %.3f, %.3f, %.3f)",                          \
                i,                                                          \
                arr[i][0],                                                  \
                arr[i][1],                                                  \
                arr[i][2],                                                  \
                arr[i][3]);                                                 \
        }                                                                   \
        if (hasMore) {                                                      \
            ImGui::TextDisabled(                                            \
                "... (%zu elements omitted) ...", arraySize - 6);           \
            for (size_t i = arraySize - previewCount; i < arraySize; ++i) { \
                ImGui::Text(                                                \
                    "[%zu]: (%.3f, %.3f, %.3f, %.3f)",                      \
                    i,                                                      \
                    arr[i][0],                                              \
                    arr[i][1],                                              \
                    arr[i][2],                                              \
                    arr[i][3]);                                             \
            }                                                               \
        }                                                                   \
    }
void StageViewerWidget::ShowFileTree()
{
    auto root = stage->get_usd_stage()->GetPseudoRoot();
    ImGuiTableFlags flags = ImGuiTableFlags_SizingFixedFit |
                            ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("stage_table", 2, flags)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch);
        DrawChild(root, true);

        ImGui::EndTable();
    }
}

void InspectorWidget::EditValue()
{
    using namespace pxr;
    UsdPrim prim = stage->get_usd_stage()->GetPrimAtPath(state->selected);
    if (!prim) {
        ImGui::TextWrapped(
            "Select a prim in the stage or viewport to edit its properties.");
        return;
    }

    // Prim Info Section
    if (ImGui::CollapsingHeader("Prim Info", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::TextUnformatted(prim.GetName().GetText());
        ImGui::TextDisabled(
            "%s%s",
            prim.GetTypeName().GetText(),
            prim.IsActive() ? "" : "  (Inactive)");
        if (draw_property_label(prim.GetPath().GetString())) {
            ImGui::SetTooltip("%s", prim.GetPath().GetText());
        }

        // Show references
        if (prim.HasAuthoredReferences()) {
            ImGui::Separator();
            ImGui::Text("References:");
            ImGui::Indent();

            auto primStack = prim.GetPrimStack();
            for (const auto& primSpec : primStack) {
                if (primSpec->HasReferences()) {
                    auto refList = primSpec->GetReferenceList();
                    for (const auto& ref : refList.GetAddedOrExplicitItems()) {
                        std::string refStr = ref.GetAssetPath();
                        if (!ref.GetPrimPath().IsEmpty()) {
                            refStr +=
                                " <" + ref.GetPrimPath().GetString() + ">";
                        }
                        ImGui::BulletText("%s", refStr.c_str());
                    }
                }
            }
            ImGui::Unindent();
        }

        // Show payloads
        if (prim.HasAuthoredPayloads()) {
            ImGui::Separator();
            ImGui::Text("Payloads:");
            ImGui::Indent();

            auto primStack = prim.GetPrimStack();
            for (const auto& primSpec : primStack) {
                if (primSpec->HasPayloads()) {
                    auto payloadList = primSpec->GetPayloadList();
                    for (const auto& payload :
                         payloadList.GetAddedOrExplicitItems()) {
                        std::string payloadStr = payload.GetAssetPath();
                        if (!payload.GetPrimPath().IsEmpty()) {
                            payloadStr +=
                                " <" + payload.GetPrimPath().GetString() + ">";
                        }
                        ImGui::BulletText("%s", payloadStr.c_str());
                    }
                }
            }
            ImGui::Unindent();
        }

    }

    // Transform controls in a collapsible section
    auto xformable =
        UsdGeomXformable::Get(stage->get_usd_stage(), state->selected);
    if (xformable) {
        if (ImGui::CollapsingHeader(
                "Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool rst_stack;
            auto xform_op = xformable.GetOrderedXformOps(&rst_stack);
            // The editor authors transforms on the decomposed stack
            // (translate/orient/scale) via animation_keys; empty stacks and
            // legacy single matrix ops are handled there (the matrix op is
            // migrated on first edit).
            bool authorable = animation_keys::IsAuthorableStack(xformable);

            // Keyframe controls (dope-sheet workflow): explicit keys at the
            // playhead; the numeric fields below only author time samples
            // while auto-key (Blender's record dot) is on.
            {
                pxr::UsdTimeCode playhead = stage->get_render_time();
                double frame = playhead.GetValue() *
                               animation_keys::GetTimeCodesPerSecond(stage);

                if (!authorable)
                    ImGui::BeginDisabled();
                if (ImGui::Button("◆ Key")) {
                    // Any xformable keys the same way — scene cameras
                    // included. A camera the view rig is LOCKED to already
                    // carries the live navigation pose (authored by the
                    // lock each tick), so keying captures what you see.
                    animation_keys::InsertTransformKey(
                        stage, state->selected, playhead);
                    if (window) {
                        window->events().emit_any(
                            "keyframes_changed", std::any());
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    ImGui::SetTooltip(
                        "Key the transform at the playhead (frame %.0f)",
                        frame);
                }
                ImGui::SameLine();
                if (ImGui::Button("◇ Del")) {
                    if (animation_keys::DeleteTransformKeyAt(
                            stage, state->selected, playhead)) {
                        if (window) {
                            window->events().emit_any(
                                "keyframes_changed", std::any());
                        }
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    ImGui::SetTooltip(
                        "Delete the key at the playhead (frame %.0f), if any",
                        frame);
                }
                if (!authorable)
                    ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextDisabled(
                    stage->is_auto_key()
                        ? "auto-key ON (edits record at frame %.0f)"
                        : "auto-key off (frame %.0f)",
                    frame);
            }

            if (authorable) {
                GfMatrix4d mat(1.0);
                // Composed local transform at the render time — works for
                // the decomposed keyframe stack as well as legacy matrix
                // ops. Re-read EVERY frame: the fields below are views of
                // the current time, so playback and scrubbing animate them.
                animation_keys::GetLocalTransform(
                    xformable, &mat, stage->get_render_time());

                GfVec3d translation = mat.ExtractTranslation();
                GfVec3d scaleVec;
                GfVec3d eulerXYZ;

                // While a transform drag is in flight (edit_active tracked
                // below the widgets), the whole trio is served from the
                // frozen editing base; idle frames re-decompose the live
                // matrix. This keeps the drag widgets' backing values stable
                // (ImGui drags fight continuously-changing values) and stops
                // the decompose->compose round trip from drifting through
                // the quatf orient channel mid-gesture.
                if (transform_edit.drag_active &&
                    transform_edit.path == state->selected) {
                    translation = transform_edit.translation;
                    eulerXYZ = transform_edit.euler_angles;
                    scaleVec = transform_edit.scale;
                }
                else {
                    // Extract scale by getting the length of each basis vector
                    scaleVec = GfVec3d(
                        GfVec3d(mat[0][0], mat[0][1], mat[0][2]).GetLength(),
                        GfVec3d(mat[1][0], mat[1][1], mat[1][2]).GetLength(),
                        GfVec3d(mat[2][0], mat[2][1], mat[2][2]).GetLength());
                    // Extract rotation using GfRotation (more stable than Euler
                    // angles)
                    GfMatrix3d rotMat3 = mat.ExtractRotationMatrix();

                    // Calculate Euler angles with proper handling of edge cases
                    double sy = -rotMat3[2][0];

                    // Clamp to avoid numerical issues
                    sy = GfClamp(sy, -1.0, 1.0);

                    if (std::abs(sy) < 0.99999) {
                        // Normal case
                        eulerXYZ[0] = atan2(rotMat3[2][1], rotMat3[2][2]) *
                                      180.0 / M_PI;             // X
                        eulerXYZ[1] = asin(sy) * 180.0 / M_PI;  // Y
                        eulerXYZ[2] = atan2(rotMat3[1][0], rotMat3[0][0]) *
                                      180.0 / M_PI;  // Z
                    }
                    else {
                        // Gimbal lock case
                        eulerXYZ[0] =
                            atan2(-rotMat3[0][1], rotMat3[1][1]) * 180.0 / M_PI;
                        eulerXYZ[1] =
                            sy > 0 ? 89.9 : -89.9;  // Clamp to safe range
                        eulerXYZ[2] = 0.0;
                    }

                    // Negate the extracted angles to match the construction
                    // logic which uses Active rotations (Fixes issue where view
                    // flips/disappears on Inspector edit due to Active/Passive
                    // mismatch)
                    eulerXYZ[0] = -eulerXYZ[0];
                    eulerXYZ[1] = -eulerXYZ[1];
                    eulerXYZ[2] = -eulerXYZ[2];
                }

                bool modified = false;
                bool editFinished = false;
                bool edit_active = false;

                // Translation
                ImGui::Text("Translation");
                ImGui::Indent();
                float trans_tmp[3] = { static_cast<float>(translation[0]),
                                       static_cast<float>(translation[1]),
                                       static_cast<float>(translation[2]) };

                const auto& style = ImGui::GetStyle();
                const float labels_width = 3.0f * ImGui::CalcTextSize("Z:").x +
                                           5.0f * style.ItemSpacing.x;
                float itemWidth = std::max(
                    1.0f,
                    (ImGui::GetContentRegionAvail().x - labels_width) / 3.0f);

                ImGui::PushItemWidth(itemWidth);
                bool transModified = false;
                DRAG_FLOAT_COMPONENT(
                    "X", trans_tmp[0], 0, transModified, editFinished, edit_active)
                DRAG_FLOAT_COMPONENT(
                    "Y", trans_tmp[1], 1, transModified, editFinished, edit_active)
                DRAG_FLOAT_COMPONENT(
                    "Z", trans_tmp[2], 2, transModified, editFinished, edit_active)
                ImGui::PopItemWidth();

                if (transModified) {
                    translation[0] = trans_tmp[0];
                    translation[1] = trans_tmp[1];
                    translation[2] = trans_tmp[2];
                    modified = true;
                }

                ImGui::Unindent();

                ImGui::Spacing();

                // Rotation (Euler angles in degrees)
                ImGui::Text("Rotation (degrees)");
                ImGui::Indent();
                float rot_tmp[3] = { static_cast<float>(eulerXYZ[0]),
                                     static_cast<float>(eulerXYZ[1]),
                                     static_cast<float>(eulerXYZ[2]) };

                ImGui::PushItemWidth(itemWidth);
                bool rotModified = false;

                DRAG_ROT_COMPONENT(
                    "X",
                    rot_tmp[0],
                    0,
                    eulerXYZ,
                    rotModified,
                    editFinished,
                    edit_active,
                    -180.f,
                    180.f)
                DRAG_ROT_COMPONENT(
                    "Y",
                    rot_tmp[1],
                    1,
                    eulerXYZ,
                    rotModified,
                    editFinished,
                    edit_active,
                    -89.9f,
                    89.9f)
                DRAG_ROT_COMPONENT(
                    "Z",
                    rot_tmp[2],
                    2,
                    eulerXYZ,
                    rotModified,
                    editFinished,
                    edit_active,
                    -180.f,
                    180.f)
                ImGui::PopItemWidth();
                ImGui::Unindent();

                if (rotModified) {
                    modified = true;
                }

                ImGui::Spacing();

                // Scale
                ImGui::Text("Scale");
                ImGui::Indent();

                // Use separate variables to avoid cross-contamination
                float scale_x = static_cast<float>(scaleVec[0]);
                float scale_y = static_cast<float>(scaleVec[1]);
                float scale_z = static_cast<float>(scaleVec[2]);

                bool scaleModified = false;

                ImGui::PushItemWidth(itemWidth);
                DRAG_SCALE_COMPONENT(
                    "X", scale_x, scaleVec, 0, scaleModified, editFinished, edit_active)
                DRAG_SCALE_COMPONENT(
                    "Y", scale_y, scaleVec, 1, scaleModified, editFinished, edit_active)
                DRAG_SCALE_COMPONENT(
                    "Z", scale_z, scaleVec, 2, scaleModified, editFinished, edit_active)
                ImGui::PopItemWidth();

                // Uniform scale button
                if (ImGui::Button("Uniform Scale")) {
                    float uniformScale = (scale_x + scale_y + scale_z) / 3.0f;
                    scaleVec[0] = scaleVec[1] = scaleVec[2] = uniformScale;
                    scaleModified = true;
                }

                if (scaleModified) {
                    modified = true;
                }

                ImGui::Unindent();

                // Persist this frame's values as the editing base. The
                // click frame captures the live pose (drag_active was false
                // when it was fed above); the frames after keep the dragged
                // values; the frame after release re-decomposes from the
                // just-authored pose.
                transform_edit.translation = translation;
                transform_edit.euler_angles = eulerXYZ;
                transform_edit.scale = scaleVec;
                transform_edit.path = state->selected;
                transform_edit.drag_active = edit_active;

                if (modified) {
                    // Reconstruct matrix from components
                    // First create scale matrix
                    GfMatrix4d scaleMat(1);
                    scaleMat[0][0] = scaleVec[0];
                    scaleMat[1][1] = scaleVec[1];
                    scaleMat[2][2] = scaleVec[2];

                    // Create rotation matrix from Euler angles using GfRotation
                    // This is more stable and avoids gimbal lock issues
                    GfRotation rotX_rotation(GfVec3d(1, 0, 0), eulerXYZ[0]);
                    GfRotation rotY_rotation(GfVec3d(0, 1, 0), eulerXYZ[1]);
                    GfRotation rotZ_rotation(GfVec3d(0, 0, 1), eulerXYZ[2]);

                    // Combine rotations: Z * Y * X (standard XYZ Euler order)
                    GfRotation combinedRotation =
                        rotZ_rotation * rotY_rotation * rotX_rotation;

                    // Convert to 3x3 matrix then to 4x4
                    GfMatrix3d rotMat3(combinedRotation.GetQuat());
                    GfMatrix4d rotMat4(1);
                    rotMat4.SetRotate(rotMat3);

                    // Combine: Scale * Rotation
                    GfMatrix4d newMat = rotMat4 * scaleMat;

                    // Set translation
                    newMat.SetTranslateOnly(translation);

                    // Verify matrix is valid before setting
                    if (!std::isnan(newMat[0][0]) &&
                        !std::isnan(newMat[3][3])) {
                        try {
                            // Auto-key off: numeric edits write the static
                            // default pose (no time samples); auto-key on:
                            // author/overwrite the sample at the playhead.
                            // Authoring goes through the decomposed stack so
                            // keyed rotations interpolate via slerp.
                            pxr::UsdTimeCode write_time =
                                stage->is_auto_key()
                                    ? stage->get_render_time()
                                    : pxr::UsdTimeCode::Default();
                            RZ_UI_EVENT("ui.transform",
                                        "{} auto_key={} rotation_xyz_deg=({:.3f},{:.3f},{:.3f})",
                                        prim.GetPath().GetText(),
                                        stage->is_auto_key(), eulerXYZ[0],
                                        eulerXYZ[1], eulerXYZ[2]);
                            animation_keys::AuthorLocalTransform(
                                xformable, newMat, write_time);
                            // Editors (dope sheet) poll the animation
                            // revision instead of window events.
                            stage->notify_animation_keys_changed();
                        }
                        catch (...) {
                            spdlog::warn("Failed to set transform matrix");
                        }
                    }
                    else {
                        spdlog::warn(
                            "Invalid transform matrix detected, skipping "
                            "update");
                    }
                }
            }
            else if (xform_op.size() > 1) {
                ImGui::TextWrapped(
                    "Complex transform stack detected. Only simple transform "
                    "editing is supported.");
                ImGui::TextDisabled(
                    "Transform stack has %zu operations", xform_op.size());
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
    }

    if (is_geometry_prim(prim) &&
        ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) {
        show_material_binding_ui(prim);
    }

    // Geometry can carry large arrays and graph state. Keep the common
    // transform and material editors visible above these USD properties.
    if (prim) {
        if (ImGui::CollapsingHeader(
                "USD Attributes",
                is_geometry_prim(prim) ? ImGuiTreeNodeFlags_None
                                       : ImGuiTreeNodeFlags_DefaultOpen)) {
            auto attributes = prim.GetAttributes();

            // Group attributes by category
            std::map<std::string, std::vector<UsdAttribute>> attributeGroups;
            for (auto&& attr : attributes) {
                std::string attrName = attr.GetName().GetString();

                if (attrName == "shader_path" &&
                    prim.IsA<pxr::UsdLuxDomeLight>() &&
                    prim.HasAttribute(pxr::TfToken("inputs:shader_path")))
                    continue;

                // Skip xformOp attributes as they're handled in Transform
                // section
                if (attrName.find("xformOp") != std::string::npos) {
                    continue;
                }

                // Categorize by namespace
                std::string category = "General";
                size_t colonPos = attrName.find(':');
                if (colonPos != std::string::npos) {
                    category = attrName.substr(0, colonPos);
                }

                attributeGroups[category].push_back(attr);
            }

            // Display attributes by category
            for (auto& [category, attrs] : attributeGroups) {
                if (attrs.empty())
                    continue;

                if (ImGui::TreeNodeEx(
                        category.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    if (!ImGui::BeginTable(
                            "properties",
                            2,
                            ImGuiTableFlags_SizingStretchProp |
                                ImGuiTableFlags_RowBg)) {
                        ImGui::TreePop();
                        continue;
                    }
                    ImGui::TableSetupColumn(
                        "Property", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                    ImGui::TableSetupColumn(
                        "Value", ImGuiTableColumnFlags_WidthStretch, 0.58f);
                    // Attribute edits follow the Transform section's
                    // keyframing semantics: auto-key on authors the sample
                    // at the playhead, off writes the static default.
                    // Reads show the value at the current render time —
                    // an unkeyed attribute falls back to its default, a
                    // keyed one shows (and edits follow) the playhead.
                    const pxr::UsdTimeCode write_time =
                        stage->is_auto_key()
                            ? stage->get_render_time()
                            : pxr::UsdTimeCode::Default();
                    const double read_time =
                        stage->get_render_time().GetValue();

                    for (auto&& attr : attrs) {
                        VtValue v;
                        // Get value at the render time first, then fall
                        // back to default (unkeyed attributes).
                        if (!attr.Get(&v, read_time)) {
                            attr.Get(&v, pxr::UsdTimeCode::Default());
                        }
                        std::string attrName = attr.GetName().GetString();
                        ImGui::PushID(attr.GetPath().GetText());
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        if (draw_property_label(attrName)) {
                            const std::string doc = attr.GetDocumentation();
                            if (doc.empty()) {
                                ImGui::SetTooltip("%s", attrName.c_str());
                            }
                            else {
                                ImGui::SetTooltip(
                                    "%s\n%s", attrName.c_str(), doc.c_str());
                            }
                        }
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-FLT_MIN);

                        // Namespace-stripped name: the custom-control key
                        // and the shader_path special case both match on
                        // "sunDirection"/"shader_path" whatever the
                        // declared namespace (inputs:, config:, bare).
                        std::string baseName =
                            attrName.substr(attrName.find_last_of(':') + 1);

                        const auto& controls = custom_attribute_controls();
                        const auto custom = controls.find(baseName);
                        if (custom != controls.end() &&
                            custom->second(prim, attr, v, write_time)) {
                            // Consumed by the domain-specific control.
                        }
                        else if (v.IsHolding<double>()) {
                            double value = v.Get<double>();
                            if (ImGui::DragScalar(
                                    "##value",
                                    ImGuiDataType_Double,
                                    &value,
                                    0.01,
                                    nullptr,
                                    nullptr,
                                    "%.3f")) {
                                attr.Set(value, write_time);
                            }
                        }
                        HANDLE_SCALAR_ATTR(
                            float, ImGui::DragFloat, 0.01f, 0.0f, 0.0f, "%.3f")
                        HANDLE_SCALAR_ATTR(int, ImGui::DragInt, 1.0f)
                        HANDLE_DRAGSCALAR_ATTR(unsigned int, ImGuiDataType_U32)
                        HANDLE_DRAGSCALAR_ATTR(int64_t, ImGuiDataType_S64)
                        HANDLE_VEC_ATTR(GfVec2f, 2)
                        HANDLE_VEC_ATTR_COLOR(GfVec3f, 3)
                        HANDLE_VEC_ATTR_COLOR(GfVec4f, 4)
                        HANDLE_VECI_ATTR(GfVec2i, 2)
                        HANDLE_VECI_ATTR(GfVec3i, 3)
                        HANDLE_VECI_ATTR(GfVec4i, 4)
                        HANDLE_VECD_ATTR(GfVec2d, 2)
                        HANDLE_VECD_ATTR_COLOR(GfVec3d, 3)
                        HANDLE_VECD_ATTR_COLOR(GfVec4d, 4)
                        else if (v.IsHolding<std::string>())
                        {
                            std::string value = v.Get<std::string>();

                            // Special handling for shader_path attributes -
                            // show as a dropdown. Works for dome lights and
                            // materials alike (inputs:shader_path on the
                            // HosekWilkieSky schema, bare shader_path on
                            // legacy domes, config:shader_path for
                            // USD 26.x material forwarding).
                            if (baseName == "shader_path") {
                                std::vector<std::string> shaderFiles;
                                shaderFiles.push_back("");  // Empty option

                                // Cached directory listing; filtered per
                                // prim type here (dome lights see dome
                                // callables, materials see eval callables).
                                bool isPrimDomeLight =
                                    prim.IsA<pxr::UsdLuxDomeLight>();
                                for (const std::string& filename :
                                     cached_callable_filenames()) {
                                    bool isDomeLightShader =
                                        filename.find("eval_dome_light") !=
                                        std::string::npos;
                                    bool isMaterialShader =
                                        (filename.find("eval_") !=
                                             std::string::npos ||
                                         filename.find("custom_") !=
                                             std::string::npos) &&
                                        filename.find("dome_light") ==
                                            std::string::npos &&
                                        filename != "eval_fallback.slang" &&
                                        filename !=
                                            "eval_standard_surface.slang" &&
                                        filename !=
                                            "eval_preview_surface.slang";

                                    if ((isPrimDomeLight &&
                                         isDomeLightShader) ||
                                        (!isPrimDomeLight &&
                                         isMaterialShader)) {
                                        shaderFiles.push_back("callables/" +
                                                              filename);
                                    }
                                }

                                // Find current selection index
                                int currentIdx = 0;
                                for (int i = 0; i < shaderFiles.size(); i++) {
                                    if (shaderFiles[i] == value) {
                                        currentIdx = i;
                                        break;
                                    }
                                }

                                // If current value is not in list and not
                                // empty, add it
                                if (currentIdx == 0 && !value.empty()) {
                                    shaderFiles.push_back(value + " (custom)");
                                    currentIdx = shaderFiles.size() - 1;
                                }

                                const char* previewText =
                                    currentIdx == 0
                                        ? "(none)"
                                        : (currentIdx < shaderFiles.size()
                                               ? shaderFiles[currentIdx].c_str()
                                               : value.c_str());

                                if (ImGui::BeginCombo("##value", previewText)) {
                                    for (int i = 0; i < shaderFiles.size();
                                         i++) {
                                        bool isSelected = (currentIdx == i);
                                        const char* label =
                                            i == 0 ? "(none)"
                                                   : shaderFiles[i].c_str();
                                        if (ImGui::Selectable(
                                                label, isSelected)) {
                                            // Remove " (custom)" suffix if
                                            // present
                                            std::string selectedPath =
                                                shaderFiles[i];
                                            size_t customPos =
                                                selectedPath.find(" (custom)");
                                            if (customPos !=
                                                std::string::npos) {
                                                selectedPath =
                                                    selectedPath.substr(
                                                        0, customPos);
                                            }
                                            const bool written = isPrimDomeLight
                                                ? sun_ui::set_dome_shader(
                                                      prim, selectedPath, write_time)
                                                : attr.Set(selectedPath, write_time);
                                            RZ_UI_EVENT(
                                                "ui.shader",
                                                "{} choice={} written={}",
                                                attr.GetPath().GetText(),
                                                selectedPath, written);
                                        }
                                        if (isSelected) {
                                            ImGui::SetItemDefaultFocus();
                                        }
                                    }
                                    ImGui::EndCombo();
                                }
                            }
                            else if (baseName == "node_json") {
                                if (ImGui::TreeNode("Raw JSON")) {
                                    if (ImGui::InputTextMultiline(
                                            "##json",
                                            &value,
                                            ImVec2(
                                                -FLT_MIN,
                                                ImGui::GetTextLineHeight() *
                                                    6))) {
                                        attr.Set(value, write_time);
                                    }
                                    ImGui::TreePop();
                                }
                            }
                            else if (ImGui::InputText("##value", &value)) {
                                attr.Set(value, write_time);
                            }
                        }
                        else if (v.IsHolding<SdfAssetPath>())
                        {
                            SdfAssetPath assetPath = v.Get<SdfAssetPath>();
                            std::string pathStr = assetPath.GetAssetPath();
                            if (ImGui::InputText("##value", &pathStr)) {
                                attr.Set(SdfAssetPath(pathStr), write_time);
                            }
                        }
                        else if (v.IsHolding<TfToken>())
                        {
                            std::string token = v.Get<TfToken>().GetString();
                            if (ImGui::InputText("##value", &token)) {
                                attr.Set(TfToken(token), write_time);
                            }
                        }
                        else
                        {
                            // Read-only display for unsupported types
                            if (v.IsArrayValued()) {
                                // For arrays, show type and size
                                size_t arraySize = v.GetArraySize();
                                std::string typeName = v.GetTypeName();
                                if (typeName.empty()) {
                                    typeName = "Unknown";
                                }

                                if (!ImGui::TreeNodeEx(
                                        "##array",
                                        ImGuiTreeNodeFlags_SpanAvailWidth,
                                        "%s [%zu]",
                                        typeName.c_str(),
                                        arraySize)) {
                                    ImGui::PopID();
                                    continue;
                                }

                                // Show preview of elements (first 3 and last 3)
                                size_t previewCount =
                                    std::min<size_t>(3, arraySize);
                                bool hasMore = arraySize > 6;

                                if (false) {
                                }  // Start the else-if chain
                                PREVIEW_SCALAR_ARRAY(
                                    VtArray<float>, "[%zu]: %.3f")
                                PREVIEW_SCALAR_ARRAY(
                                    VtArray<double>, "[%zu]: %.3f")
                                PREVIEW_SCALAR_ARRAY(VtArray<int>, "[%zu]: %d")
                                PREVIEW_SCALAR_ARRAY(
                                    VtArray<unsigned int>, "[%zu]: %u")
                                PREVIEW_SCALAR_ARRAY(
                                    VtArray<int64_t>, "[%zu]: %" PRId64)
                                PREVIEW_SCALAR_ARRAY(
                                    VtArray<uint64_t>, "[%zu]: %" PRIu64)
                                PREVIEW_VEC2_ARRAY(VtArray<GfVec2f>)
                                PREVIEW_VEC2_ARRAY(VtArray<GfVec2d>)
                                PREVIEW_VEC2_ARRAY(VtArray<GfVec2i>)
                                PREVIEW_VEC3_ARRAY(VtArray<GfVec3f>)
                                PREVIEW_VEC3_ARRAY(VtArray<GfVec3d>)
                                PREVIEW_VEC3_ARRAY(VtArray<GfVec3i>)
                                PREVIEW_VEC4_ARRAY(VtArray<GfVec4f>)
                                PREVIEW_VEC4_ARRAY(VtArray<GfVec4d>)
                                PREVIEW_VEC4_ARRAY(VtArray<GfVec4i>)
                                else if (v.IsHolding<VtArray<std::string>>())
                                {
                                    auto arr = v.Get<VtArray<std::string>>();
                                    for (size_t i = 0; i < previewCount; ++i) {
                                        ImGui::Text(
                                            "[%zu]: \"%s\"", i, arr[i].c_str());
                                    }
                                    if (hasMore) {
                                        ImGui::TextDisabled(
                                            "... (%zu elements omitted) ...",
                                            arraySize - 6);
                                        for (size_t i =
                                                 arraySize - previewCount;
                                             i < arraySize;
                                             ++i) {
                                            ImGui::Text(
                                                "[%zu]: \"%s\"",
                                                i,
                                                arr[i].c_str());
                                        }
                                    }
                                }
                                else if (v.IsHolding<VtArray<TfToken>>())
                                {
                                    auto arr = v.Get<VtArray<TfToken>>();
                                    for (size_t i = 0; i < previewCount; ++i) {
                                        ImGui::Text(
                                            "[%zu]: %s", i, arr[i].GetText());
                                    }
                                    if (hasMore) {
                                        ImGui::TextDisabled(
                                            "... (%zu elements omitted) ...",
                                            arraySize - 6);
                                        for (size_t i =
                                                 arraySize - previewCount;
                                             i < arraySize;
                                             ++i) {
                                            ImGui::Text(
                                                "[%zu]: %s",
                                                i,
                                                arr[i].GetText());
                                        }
                                    }
                                }
                                else
                                {
                                    // Unknown array type - show type name
                                    std::string typeName = v.GetTypeName();
                                    if (typeName.empty()) {
                                        typeName = "Unknown array type";
                                    }
                                    ImGui::TextDisabled(
                                        "(preview not available for %s)",
                                        typeName.c_str());
                                }

                                ImGui::TreePop();
                            }
                            else {
                                // For scalar unsupported types, show type name
                                std::string typeName = v.GetTypeName();
                                if (typeName.empty()) {
                                    typeName = "void";
                                }
                                ImGui::TextDisabled("[%s]", typeName.c_str());
                            }
                        }

                        if (ui_trace::enabled() && ImGui::IsItemEdited())
                            RZ_UI_EVENT("ui.property", "{} active={}",
                                        attr.GetPath().GetText(),
                                        ImGui::IsItemActive());
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                    ImGui::TreePop();
                }
            }
        }
    }

    // Relationships in a collapsible section
    if (prim) {
        if (ImGui::CollapsingHeader("Relationships")) {
            auto relationships = prim.GetRelationships();

            if (relationships.empty()) {
                ImGui::TextDisabled("No relationships");
            }
            else if (
                ImGui::BeginTable(
                    "relationships",
                    2,
                    ImGuiTableFlags_SizingStretchProp |
                        ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn(
                    "Relationship", ImGuiTableColumnFlags_WidthStretch, 0.42f);
                ImGui::TableSetupColumn(
                    "Target", ImGuiTableColumnFlags_WidthStretch, 0.58f);
                for (auto&& rel : relationships) {
                    std::string relName = rel.GetName().GetString();
                    ImGui::PushID(rel.GetPath().GetText());
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (draw_property_label(relName)) {
                        ImGui::SetTooltip("%s", relName.c_str());
                    }
                    ImGui::TableNextColumn();

                    // Get relationship targets
                    SdfPathVector targets;
                    rel.GetTargets(&targets);

                    if (targets.empty()) {
                        ImGui::TextDisabled("(no targets)");
                    }
                    else {
                        // Display targets as clickable links
                        for (const auto& target : targets) {
                            if (ImGui::TextLink(target.GetText())) {
                                select_prim(window, *state, target);
                            }

                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(
                                    "Click to navigate to %s",
                                    target.GetText());
                            }
                        }
                    }

                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
    }
}

void StageViewerWidget::select_file()
{
    auto instance = IGFD::FileDialog::Instance();

    // Open the dialog on first call
    static bool dialog_opened = false;
    if (!dialog_opened) {
        IGFD::FileDialogConfig config;
        config.path = "../../Assets";
        instance->OpenDialog(
            "SelectFile",
            "Choose USD File",
            "USD Files{.usd,.usda,.usdc,.usdz}",
            config);
        dialog_opened = true;
    }

    if (instance->Display("SelectFile")) {
        if (instance->IsOk()) {
            auto selected_file = instance->GetFilePathName();
            spdlog::info("Selected file for import: {}", selected_file);

            stage->import_usd_as_payload(selected_file, selecting_file_base);
        }

        // Dialog closed
        instance->Close();
        is_selecting_file = false;
        dialog_opened = false;
    }
}

void StageViewerWidget::remove_prim_logic()
{
    if (delete_pass_id == 3) {
        stage->remove_prim(to_delete);
        state->materials_cache_dirty = true;
    }

    if (delete_pass_id == 2) {
        stage->add_prim(to_delete);
        state->materials_cache_dirty = true;
    }

    if (delete_pass_id == 1) {
        stage->remove_prim(to_delete);
        state->materials_cache_dirty = true;
    }

    if (delete_pass_id > 0) {
        delete_pass_id--;
    }
}

void StageViewerWidget::show_right_click_menu()
{
    if (ImGui::BeginPopupContextWindow("Prim Operation")) {
        auto action = [&](const char* label) {
            if (!ImGui::MenuItem(label))
                return false;
            RZ_UI_EVENT("ui.prim_action", "target={} command={}",
                        state->selected.GetText(), label);
            return true;
        };
        if (ImGui::BeginMenu("Create Geometry")) {
            if (action("Mesh")) {
                stage->create_mesh(state->selected);
            }
            if (action("Cylinder")) {
                stage->create_cylinder(state->selected);
            }
            if (action("Sphere")) {
                stage->create_sphere(state->selected);
            }

            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Create Light")) {
            if (action("Sky Rig (Hosek)")) {
                // Atmosphere entry: HosekWilkieSky + synced child sun.
                // Select it so the Inspector's polar sun control is
                // immediately on screen.
                auto sky = stage->create_sky_rig(state->selected);
                if (sky) {
                    select_prim(window, *state, sky.GetPath());
                }
            }
            if (action("Dome Light")) {
                stage->create_dome_light(state->selected);
            }
            if (action("Disk Light")) {
                stage->create_disk_light(state->selected);
            }
            if (action("Distant Light")) {
                stage->create_distant_light(state->selected);
            }
            if (action("Rect Light")) {
                stage->create_rect_light(state->selected);
            }
            if (action("Sphere Light")) {
                stage->create_sphere_light(state->selected);
            }
            ImGui::EndMenu();
        }

        // create_material
        if (ImGui::BeginMenu("Create Material")) {
            if (action("Material")) {
                stage->create_material(state->selected);
                state->materials_cache_dirty = true;
            }
            if (action("Scratch Material")) {
                auto material = stage->create_material(state->selected);
                state->materials_cache_dirty = true;
            }

            ImGui::EndMenu();
        }

        // Material-specific operations
        auto prim = stage->get_usd_stage()->GetPrimAtPath(state->selected);
        if (prim && is_material_prim(prim)) {
            ImGui::Separator();
            if (action("Edit MaterialX Node Graph")) {
                open_material_editor(state->selected);
            }
            if (action("View MaterialX Document")) {
                open_material_document_viewer(state->selected);
            }
        }

        if (state->selected != pxr::SdfPath("/")) {
            if (action("Import...")) {
                is_selecting_file = true;
                selecting_file_base = state->selected;
            }
            if (action("Edit")) {
                // Broadcast an editor-creation request on the event bus so
                // any subscriber can open the editor (see
                // GUI/viewport_events.h).
                if (window) {
                    window->events().emit_any(
                        ViewportEvents::EDITOR_CREATION,
                        std::any(state->selected));
                }
            }

            if (action("Delete")) {
                to_delete = state->selected;
                delete_pass_id = 3;
            }
        }

        ImGui::EndPopup();
    }
}

void StageViewerWidget::DrawChild(const pxr::UsdPrim& prim, bool is_root)
{
    auto flags =
        ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
    if (is_root) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }

    // Hidden prims (the rig's /metadata subtree, a migrated legacy
    // /FreeCamera) are editor state, not scene content — keep them out of
    // the tree. Children are filtered on the fly; the leaf test counts
    // visible children only.
    std::vector<pxr::UsdPrim> children;
    for (const pxr::UsdPrim& child : prim.GetChildren()) {
        if (!child.IsHidden())
            children.push_back(child);
    }

    bool is_leaf = children.empty();
    if (is_leaf) {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_Bullet |
                 ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }

    if (prim.GetPath() == state->selected) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }

    ImGui::TableNextRow();
    ImGui::TableNextColumn();

    bool open = ImGui::TreeNodeEx(prim.GetName().GetText(), flags);

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        select_prim(window, *state, prim.GetPath());
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        select_prim(window, *state, prim.GetPath());
        ImGui::OpenPopup("Prim Operation");
    }

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(prim.GetTypeName().GetText());

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        select_prim(window, *state, prim.GetPath());
    }

    if (!is_leaf) {
        if (open) {
            for (const pxr::UsdPrim& child : children) {
                DrawChild(child);
            }

            ImGui::TreePop();
        }
    }

    if (prim.GetPath() == state->selected) {
        show_right_click_menu();
    }
    if (is_selecting_file) {
        select_file();
    }
}

void StagePanelsState::listen_to_viewport(EventBus& events)
{
    if (!viewport_pick_subscription) {
        viewport_pick_subscription = events.subscribe_any_scoped(
            "viewport_prim_picked", [this, &events](const std::any& data) {
                const auto* path = std::any_cast<pxr::SdfPath>(&data);
                if (path && selected != *path) {
                    selected = *path;
                    events.emit_any("prim_selected", selected);
                }
            });
    }
}

void StagePanelsState::reset_scene()
{
    selected = pxr::SdfPath();
    all_materials.clear();
    materials_cache_dirty = true;
}

bool StageViewerWidget::BuildUI()
{
    if (window) {
        state->listen_to_viewport(window->events());
    }
    ShowFileTree();
    remove_prim_logic();

    return true;
}

bool InspectorWidget::BuildUI()
{
    if (window) {
        state->listen_to_viewport(window->events());
    }
    EditValue();

    return true;
}

StageViewerWidget::StageViewerWidget(
    Stage* stage,
    std::shared_ptr<StagePanelsState> state)
    : stage(stage),
      state(std::move(state))
{
}

StageViewerWidget::~StageViewerWidget()
{
}

InspectorWidget::InspectorWidget(
    Stage* stage,
    std::shared_ptr<StagePanelsState> state)
    : stage(stage),
      state(std::move(state))
{
}

InspectorWidget::~InspectorWidget()
{
}

void InspectorWidget::collect_all_materials()
{
    if (!state->materials_cache_dirty) {
        return;
    }

    ui_trace::Scope collect("material.list_refresh", 0);
    state->all_materials.clear();
    auto stage_ref = stage->get_usd_stage();

    for (auto prim : stage_ref->Traverse()) {
        if (is_material_prim(prim)) {
            state->all_materials.push_back(prim.GetPath());
        }
    }

    state->materials_cache_dirty = false;
}

void StageViewerWidget::open_material_editor(const pxr::SdfPath& material_path)
{
    // Trigger window callback to create the actual widget
    if (window) {
        window->events().emit(
            "material_editor_requested", material_path.GetString());
    }
}

void StageViewerWidget::open_material_document_viewer(
    const pxr::SdfPath& material_path)
{
    // Emit event to create document viewer
    if (window) {
        window->events().emit(
            "material_doc_viewer_requested", material_path.GetString());
    }
}

void InspectorWidget::show_material_binding_ui(pxr::UsdPrim& prim)
{
    using namespace pxr;

    UsdShadeMaterialBindingAPI bindingAPI(prim);
    auto boundMaterial = bindingAPI.GetDirectBinding().GetMaterial();
    std::string current_material = "None";

    if (boundMaterial) {
        current_material = boundMaterial.GetPrim().GetPath().GetString();
    }

    // Collect all available materials
    collect_all_materials();

    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##material_binding", current_material.c_str())) {
        // "None" option to unbind
        if (ImGui::Selectable("None", current_material == "None") &&
            boundMaterial) {
            RZ_UI_EVENT("ui.unbind", "{} from={}",
                        prim.GetPath().GetText(), current_material);
            ui_trace::Scope unbind("material.unbind", 0);
            bindingAPI.UnbindAllBindings();
        }

        // List all available materials
        for (const auto& mat_path : state->all_materials) {
            bool is_selected = (current_material == mat_path.GetString());
            if (ImGui::Selectable(mat_path.GetString().c_str(), is_selected)) {
                // Bind the state->selected material
                auto material_prim =
                    stage->get_usd_stage()->GetPrimAtPath(mat_path);
                if (material_prim) {
                    if (!prim.HasAPI<UsdShadeMaterialBindingAPI>()) {
                        bindingAPI = UsdShadeMaterialBindingAPI::Apply(prim);
                    }
                    if (bindingAPI) {
                        RZ_UI_EVENT("ui.bind", "{} from={} to={}",
                                    prim.GetPath().GetText(), current_material,
                                    mat_path.GetText());
                        ui_trace::Scope bind("material.bind", 0);
                        bindingAPI.Bind(UsdShadeMaterial(material_prim));
                        spdlog::info(
                            "Bound material {} to {}",
                            mat_path.GetString(),
                            prim.GetPath().GetString());
                    }
                }
            }

            if (is_selected) {
                ImGui::SetItemDefaultFocus();
            }
        }

        ImGui::EndCombo();
    }

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip("%s", current_material.c_str());
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
