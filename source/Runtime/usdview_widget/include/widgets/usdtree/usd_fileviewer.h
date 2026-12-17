#pragma once

#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/timeCode.h>

#include <memory>
#include <string>
#include <vector>

#include "GUI/widget.h"
#include "events/event_bus.h"
#include "widgets/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE
class Stage;
class NodeSystem;

namespace sun_ui {

// Write the light input observed by Hydra, preserving legacy animated domes.
USDVIEW_WIDGET_API bool set_dome_shader(
    const pxr::UsdPrim& dome,
    const std::string& path,
    pxr::UsdTimeCode time);

// Elevation/azimuth <-> dome-local sun direction (+Y up), the convention of
// the HosekWilkieSky rig's inputs:sunDirection. Pure math, no UI — the
// Inspector's polar sliders and the tests share it. Elevation is clamped to
// [0, 90] degrees (the Hosek model is undefined below the horizon).
USDVIEW_WIDGET_API pxr::GfVec3f direction_from_elevation_azimuth(
    float elevation_deg,
    float azimuth_deg);
USDVIEW_WIDGET_API void elevation_azimuth_from_direction(
    const pxr::GfVec3f& dir,
    float& elevation_deg,
    float& azimuth_deg);

}  // namespace sun_ui

// State shared between the stage panels: the current selection (also
// broadcast as the "prim_selected" event) and the material cache (invalidated
// by tree edits, consumed by the Inspector's material binding UI). Owned via
// shared_ptr so all panels (and their Window-menu factories) always agree,
// even across widget recreation.
//
// Timeline state (playing / auto-key) is NOT here anymore — it lives on
// Stage (set_playing/set_auto_key) so headless Stage::tick loops and the
// editors share one owner; the view camera lives in Stage's CameraRig.
struct USDVIEW_WIDGET_API StagePanelsState {
    pxr::SdfPath selected;
    std::vector<pxr::SdfPath> all_materials;
    bool materials_cache_dirty = true;

    void listen_to_viewport(EventBus& events);
    void reset_scene();

   private:
    EventBus::Subscription viewport_pick_subscription;
};

// Left panel: stage file tree, selection, prim creation/deletion/import via
// the right-click menu.
class USDVIEW_WIDGET_API StageViewerWidget : public IWidget {
   public:
    StageViewerWidget(Stage* stage, std::shared_ptr<StagePanelsState> state);
    ~StageViewerWidget() override;

    bool BuildUI() override;

    std::string GetWindowUniqueName() override
    {
        return "Stage Viewer";
    }

   private:
    void ShowFileTree();
    void select_file();
    void remove_prim_logic();
    void show_right_click_menu();
    void DrawChild(const pxr::UsdPrim& prim, bool is_root = false);
    void open_material_editor(const pxr::SdfPath& material_path);
    void open_material_document_viewer(const pxr::SdfPath& material_path);

    Stage* stage;
    std::shared_ptr<StagePanelsState> state;

    pxr::SdfPath to_delete;  // workaround for deleting prims. usdview has cache
                             // that cannot be safely deleted
    int delete_pass_id = 0;

    bool is_selecting_file = false;
    pxr::SdfPath selecting_file_base;

};

// Right panel: property editor for the selected prim (attributes, transform,
// material binding).
class USDVIEW_WIDGET_API InspectorWidget : public IWidget {
   public:
    InspectorWidget(Stage* stage, std::shared_ptr<StagePanelsState> state);
    ~InspectorWidget() override;

    bool BuildUI() override;

    std::string GetWindowUniqueName() override
    {
        return "Inspector";
    }

   private:
    // Editing base for the Transform panel's drag widgets. Idle frames
    // re-decompose the live pose at the render time — the numeric fields are
    // views of the CURRENT time, so playback and scrubbing update them. While
    // any transform drag is active the captured values stay frozen for the
    // whole gesture: ImGui drags fight continuously-changing backing values,
    // and the decompose->compose round trip drifts through the quatf orient
    // channel.
    struct TransformEditState {
        pxr::SdfPath path;
        pxr::GfVec3d translation;
        pxr::GfVec3d euler_angles;
        pxr::GfVec3d scale;
        bool drag_active = false;
    };

    void EditValue();
    void show_material_binding_ui(pxr::UsdPrim& prim);
    void collect_all_materials();

    Stage* stage;
    std::shared_ptr<StagePanelsState> state;
    TransformEditState transform_edit;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
