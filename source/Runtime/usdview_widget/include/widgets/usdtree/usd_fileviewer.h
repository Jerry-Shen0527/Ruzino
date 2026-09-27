#pragma once

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>

#include <memory>
#include <vector>

#include "GUI/widget.h"
#include "widgets/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE
class Stage;
class NodeSystem;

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

    bool viewport_event_subscribed = false;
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
    // Cached transform values to avoid recomputing from matrix every frame.
    // Kept behind a shared_ptr so the "camera_transform_modified"
    // subscription can hold it without dangling after the widget is closed.
    struct TransformCache {
        pxr::SdfPath path;
        pxr::GfVec3d euler_angles;
        pxr::GfVec3d scale;
        bool valid = false;
    };

    void EditValue();
    void show_material_binding_ui(pxr::UsdPrim& prim);
    void collect_all_materials();

    Stage* stage;
    std::shared_ptr<StagePanelsState> state;
    std::shared_ptr<TransformCache> transform_cache =
        std::make_shared<TransformCache>();

    bool events_subscribed = false;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
