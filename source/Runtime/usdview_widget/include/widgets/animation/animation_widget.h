#pragma once

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "GUI/widget.h"
#include "pxr/usd/sdf/path.h"
#include "pxr/usd/usd/attribute.h"
#include "widgets/animation/animation_keys.h"
#include "widgets/api.h"
#include "widgets/usdtree/usd_fileviewer.h"

RUZINO_NAMESPACE_OPEN_SCOPE

class Stage;

// Bottom panel: Blender-style dope sheet over USD time samples.
//
// Left: channel list — one summary row per animated prim (union of its keys)
// with one child row per keyed attribute ("Transform" for the matrix op).
// Right: frame ruler, playhead and keyframe diamonds connected by lines
// (visual language follows Blender's keyframes_draw.cc: diamonds for channel
// keys, thin connector between first/last key, small bars on summary rows).
//
// Explicit keyframing lives here: ◆ Key writes the currently displayed value
// as a time sample at the playhead, the auto-key toggle (record dot) gates
// whether viewport navigation/edits author samples at all, keys can be
// dragged to retime or deleted. The Camera group lists the SCENE cameras
// (Stage discovery); the view camera itself is Stage-owned editor state
// (CameraRig) and is never keyed — lock it to a camera to animate that
// camera from the view.
class USDVIEW_WIDGET_API AnimationWidget : public IWidget {
   public:
    AnimationWidget(Stage* stage, std::shared_ptr<StagePanelsState> state);
    ~AnimationWidget() override;

    bool BuildUI() override;

    std::string GetWindowUniqueName() override
    {
        return "Animation";
    }

   private:
    enum class RowType { GroupHeader, PrimSummary, AttrChannel };

    struct Row {
        RowType type = RowType::GroupHeader;
        pxr::SdfPath prim;
        pxr::UsdAttribute attr;  // AttrChannel only; may be invalid for
                                 // not-yet-keyed synthesized channels
        std::string label;
        std::string open_key;  // prim path (header/summary rows)
        bool is_camera = false;
        std::vector<double> keys;  // sample times (union for summary rows)
    };

    struct KeyRef {
        pxr::UsdAttribute attr;
        double time = 0.0;
    };

    // --- model ---
    void rebuild_rows();
    // Key times of every channel row, merged (for prev/next-key jumps).
    std::vector<double> all_displayed_keys() const;

    // --- drawing ---
    void draw_toolbar();
    void draw_frame_range();
    void draw_channel_list(float list_width, float ruler_h);
    void draw_timeline(float row_h, float ruler_h);
    void sync_vertical_scroll();

    // --- interaction helpers ---
    void key_target_prim();      // ◆ Key on selection (or the camera)
    void delete_selected_key();  // timeline key selection or playhead key
    void scrub_to_frame(double frame);
    std::optional<KeyRef> pick_key(
        const ImVec2& mouse,
        float row_h,
        float ruler_h,
        const ImVec2& origin,
        double px_per_frame,
        double frame0,
        double tps) const;

    Stage* stage;
    std::shared_ptr<StagePanelsState> state;

    bool rows_dirty = true;
    EventBus::Subscription selection_subscription;
    EventBus::Subscription keyframes_subscription;
    EventBus::Subscription reload_subscription;
    // Last-seen Stage::animation_revision — lock-driven auto-key writes
    // have no window event, the widget polls this each frame.
    uint64_t last_animation_revision = 0;

    std::vector<Row> rows;
    std::unordered_map<std::string, bool> group_open;  // group headers
    std::unordered_map<std::string, bool> prim_open;   // prim expansion
    double last_rebuild_time = -1.0e9;
    bool force_rebuild = false;

    std::optional<KeyRef> selected_key;
    std::optional<int> edited_start_frame;
    std::optional<int> edited_end_frame;
    int selected_channel_row = -1;
    bool scrubbing = false;
    bool dragging_key = false;
    // Press position of the left click that entered dragging_key — the
    // retime on release is suppressed unless the mouse actually moved.
    ImVec2 drag_start_pos = ImVec2(0.0f, 0.0f);

    // Right-click context state.
    enum class CtxHit { None, Key, ChannelRow, PrimRow };
    CtxHit ctx_hit = CtxHit::None;
    pxr::UsdAttribute ctx_attr;
    pxr::SdfPath ctx_prim;
    bool ctx_prim_is_camera = false;
    double ctx_time = 0.0;

    float scroll_sync = 0.0f;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
