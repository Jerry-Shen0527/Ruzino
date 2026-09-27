#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "widgets/animation/animation_widget.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "GUI/window.h"
#include "imgui.h"
#include "pxr/usd/usd/prim.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "stage/stage.hpp"
#include "widgets/usdtree/usd_fileviewer.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace {

// Key colors follow Blender's dope sheet: pale-yellow diamonds with a darker
// border, orange when selected, a thin gray connector between the first and
// last key of a channel, and a blue playhead.
constexpr ImU32 kKeyFill = IM_COL32(233, 214, 112, 255);
constexpr ImU32 kKeyBorder = IM_COL32(96, 80, 32, 255);
constexpr ImU32 kKeySelFill = IM_COL32(244, 136, 48, 255);
constexpr ImU32 kKeySelBorder = IM_COL32(140, 70, 20, 255);
constexpr ImU32 kConnector = IM_COL32(160, 160, 160, 120);
constexpr ImU32 kPlayhead = IM_COL32(86, 156, 214, 230);

void draw_diamond(
    ImDrawList* dl,
    const ImVec2& c,
    float half,
    ImU32 fill,
    ImU32 border)
{
    const ImVec2 a(c.x, c.y - half), b(c.x + half, c.y), c2(c.x, c.y + half),
        d(c.x - half, c.y);
    dl->AddQuadFilled(a, b, c2, d, fill);
    dl->AddQuad(a, b, c2, d, border, 1.3f);
}

// Ruler label step: smallest "nice" step that keeps labels >= ~55px apart.
double pick_label_step(double px_per_frame)
{
    const double steps[] = { 1, 2, 5, 10, 25, 50, 100, 250, 500, 1000 };
    for (double s : steps) {
        if (s * px_per_frame >= 55.0)
            return s;
    }
    return 1000.0;
}

}  // namespace

AnimationWidget::AnimationWidget(
    Stage* stage_,
    std::shared_ptr<StagePanelsState> state_)
    : stage(stage_),
      state(std::move(state_))
{
}

AnimationWidget::~AnimationWidget() = default;

// --- model -------------------------------------------------------------------

void AnimationWidget::rebuild_rows()
{
    rows.clear();
    auto usd = stage ? stage->get_usd_stage() : nullptr;
    if (!usd || !state)
        return;

    auto keyed = animation_keys::GetKeyedPrims(stage);
    std::unordered_map<std::string, size_t> keyed_index;
    for (size_t i = 0; i < keyed.size(); ++i)
        keyed_index[keyed[i].path.GetString()] = i;

    // Scene cameras come from Stage discovery (visible UsdGeomCamera prims,
    // main first) — camera creation is optional, the group is simply empty
    // without one. The old hardcoded /FreeCamera row is gone: the view
    // camera is Stage-owned editor state and is never keyed directly.
    std::set<std::string> camera_paths;
    for (auto& p : stage->get_scene_cameras())
        camera_paths.insert(p.GetString());
    bool selected_is_camera =
        camera_paths.count(state->selected.GetString()) > 0;
    // Only the main camera's channels default open; extra cameras stay
    // collapsed until clicked.
    auto main_camera = stage->get_main_camera();

    auto add_prim = [&](const pxr::SdfPath& path, bool is_camera) {
        animation_keys::KeyedPrim synth;  // not-keyed fallback, lives to the
                                          // end of this lambda call
        const animation_keys::KeyedPrim* kp = nullptr;
        auto it = keyed_index.find(path.GetString());
        if (it != keyed_index.end()) {
            kp = &keyed[it->second];
        }
        else {
            // Not keyed yet: synthesize one channel per ordered xform op
            // (Translate / Orient / Scale on the decomposed stack) so the
            // rows are visible and can be keyed from the context menu.
            synth.path = path;
            auto prim = usd->GetPrimAtPath(path);
            synth.name = prim.GetName();
            pxr::UsdGeomXformable xformable(prim);
            if (prim && prim.IsA<pxr::UsdGeomXformable>()) {
                bool resets = false;
                for (auto& op : xformable.GetOrderedXformOps(&resets)) {
                    synth.attributes.push_back(
                        { op.GetAttr(),
                          animation_keys::PrettyAttributeName(op.GetOpName()),
                          {} });
                }
            }
            kp = &synth;
        }

        Row summary;
        summary.type = RowType::PrimSummary;
        summary.prim = path;
        summary.label = kp->name;
        summary.open_key = path.GetString();
        summary.is_camera = is_camera;
        summary.keys = kp->summary_times;
        rows.push_back(summary);

        bool default_open =
            (is_camera && path == main_camera) || path == state->selected;
        bool open = prim_open.count(summary.open_key)
                        ? prim_open[summary.open_key]
                        : default_open;
        if (open) {
            for (auto& channel : kp->attributes) {
                Row row;
                row.type = RowType::AttrChannel;
                row.prim = path;
                row.attr = channel.attribute;
                row.label = channel.display_name;
                row.open_key = path.GetString();
                row.is_camera = is_camera;
                row.keys = channel.times;
                rows.push_back(row);
            }
        }
    };

    if (!camera_paths.empty()) {
        Row camera_header;
        camera_header.type = RowType::GroupHeader;
        camera_header.label =
            "Camera (" + std::to_string(camera_paths.size()) + ")";
        camera_header.open_key = "Camera";
        rows.push_back(camera_header);
        // Camera/Selection default open (same default the channel list's
        // arrow uses); the Stage group defaults collapsed.
        bool open = group_open.count("Camera") ? group_open["Camera"] : true;
        if (open) {
            for (auto& path : stage->get_scene_cameras())
                add_prim(path, true);
        }
    }

    if (!state->selected.IsEmpty() && !selected_is_camera) {
        Row sel_header;
        sel_header.type = RowType::GroupHeader;
        sel_header.label = "Selection";
        sel_header.open_key = "Selection";
        rows.push_back(sel_header);
        bool open =
            group_open.count("Selection") ? group_open["Selection"] : true;
        if (open)
            add_prim(state->selected, false);
    }

    std::vector<const animation_keys::KeyedPrim*> rest;
    for (auto& kp : keyed) {
        if (camera_paths.count(kp.path.GetString()) ||
            kp.path == state->selected)
            continue;
        rest.push_back(&kp);
    }
    if (!rest.empty()) {
        Row stage_header;
        stage_header.type = RowType::GroupHeader;
        stage_header.label = "Stage (" + std::to_string(rest.size()) + ")";
        stage_header.open_key = "Stage";
        rows.push_back(stage_header);

        bool open = group_open.count("Stage") ? group_open["Stage"] : false;
        if (open) {
            for (auto* kp : rest)
                add_prim(kp->path, false);
        }
    }
}

std::vector<double> AnimationWidget::all_displayed_keys() const
{
    std::set<double> merged;
    for (auto& row : rows) {
        if (row.type == RowType::AttrChannel)
            merged.insert(row.keys.begin(), row.keys.end());
    }
    return std::vector<double>(merged.begin(), merged.end());
}

// --- interaction helpers
// -------------------------------------------------------

void AnimationWidget::scrub_to_frame(double frame)
{
    double tps = animation_keys::GetTimeCodesPerSecond(stage);
    auto range = animation_keys::GetFrameRange(stage);
    frame = std::clamp(frame, range.first, range.second);
    stage->set_render_time(animation_keys::SnapToFrame(stage, frame / tps));
}

void AnimationWidget::key_target_prim()
{
    // Target priority: selection, else the main camera (when one exists —
    // camera creation is optional). Cameras key like any other prim: a
    // locked camera already carries the live view pose authored by the
    // lock, so the key pins exactly what the viewport shows.
    pxr::SdfPath target = (state && !state->selected.IsEmpty())
                              ? state->selected
                              : stage->get_main_camera();
    if (target.IsEmpty() || !stage->get_usd_stage()->GetPrimAtPath(target)) {
        force_rebuild = true;
        return;
    }
    animation_keys::InsertTransformKey(stage, target, stage->get_render_time());
    if (window)
        window->events().emit_any("keyframes_changed", std::any());
    force_rebuild = true;
    *rows_dirty = true;
}

void AnimationWidget::delete_selected_key()
{
    bool deleted = false;
    if (selected_key && selected_key->attr) {
        deleted = animation_keys::DeleteKeyAt(
            stage, selected_key->attr, pxr::UsdTimeCode(selected_key->time));
        selected_key.reset();
    }
    else if (stage && stage->get_usd_stage() && state) {
        // No key picked: delete the keys at the playhead on every xform op
        // of the target prim (selected prim, else the main camera).
        pxr::SdfPath target = !state->selected.IsEmpty()
                                  ? state->selected
                                  : stage->get_main_camera();
        if (!target.IsEmpty()) {
            deleted = animation_keys::DeleteTransformKeyAt(
                stage, target, stage->get_render_time());
        }
    }

    if (deleted && window)
        window->events().emit_any("keyframes_changed", std::any());
    force_rebuild = true;
    *rows_dirty = true;
}

std::optional<AnimationWidget::KeyRef> AnimationWidget::pick_key(
    const ImVec2& mouse,
    float row_h,
    float ruler_h,
    const ImVec2& origin,
    double px_per_frame,
    double frame0,
    double tps) const
{
    auto x_of = [&](double frame) {
        return (float)(origin.x + (frame - frame0) * px_per_frame);
    };

    float rel = mouse.y - (origin.y + ruler_h);
    int index = (int)std::floor(rel / row_h);
    if (index < 0 || index >= (int)rows.size())
        return std::nullopt;
    const Row& row = rows[index];
    if (row.type != RowType::AttrChannel || !row.attr)
        return std::nullopt;

    std::optional<KeyRef> best;
    float best_dist = 8.0f;  // pick radius in px
    for (double t : row.keys) {
        float x = x_of(t * tps);
        float dist = std::fabs(mouse.x - x);
        if (dist <= best_dist) {
            best_dist = dist;
            best = KeyRef{ row.attr, t };
        }
    }
    return best;
}

// --- frame ---

bool AnimationWidget::BuildUI()
{
    if (!events_subscribed && window) {
        events_subscribed = true;
        auto dirty = rows_dirty;
        window->events().subscribe_any(
            "camera_transform_modified",
            [dirty](const std::any&) { *dirty = true; });
        window->events().subscribe_any(
            "prim_selected", [dirty](const std::any&) { *dirty = true; });
        window->events().subscribe_any(
            "keyframes_changed", [dirty](const std::any&) { *dirty = true; });
        window->events().subscribe(
            "stage_reloaded", [dirty](const std::string&) { *dirty = true; });
    }

    // Lock-driven auto-key writes carry no window event; poll the stage's
    // animation revision (bumped by every keyframe write).
    if (stage) {
        uint64_t rev = stage->animation_revision();
        if (rev != last_animation_revision) {
            last_animation_revision = rev;
            *rows_dirty = true;
        }
    }

    if (*rows_dirty) {
        double now = ImGui::GetTime();
        // The full stage rescan is throttled; explicit key edits force an
        // immediate rebuild.
        if (force_rebuild || now - last_rebuild_time > 0.2) {
            rebuild_rows();
            last_rebuild_time = now;
            force_rebuild = false;
            *rows_dirty = false;
        }
    }

    draw_toolbar();

    float avail = ImGui::GetContentRegionAvail().x;
    float list_w = std::clamp(avail * 0.30f, 200.0f, 400.0f);
    float row_h = ImGui::GetTextLineHeightWithSpacing();
    float ruler_h = std::max(24.0f, row_h + 8.0f);

    draw_channel_list(list_w, row_h, ruler_h);
    ImGui::SameLine();
    draw_timeline(row_h, ruler_h);

    return true;
}

// --- toolbar ---

void AnimationWidget::draw_toolbar()
{
    double tps = animation_keys::GetTimeCodesPerSecond(stage);
    double cur_frame = stage->get_render_time().GetValue() * tps;
    auto range = animation_keys::GetFrameRange(stage);

    if (ImGui::Button("|<"))
        scrub_to_frame(range.first);
    ImGui::SameLine();
    if (ImGui::Button("<"))
        scrub_to_frame(cur_frame - 1.0);
    ImGui::SameLine();
    if (ImGui::Button(stage->is_playing() ? "Pause" : "Play"))
        stage->set_playing(!stage->is_playing());
    ImGui::SameLine();
    if (ImGui::Button(">"))
        scrub_to_frame(cur_frame + 1.0);
    ImGui::SameLine();
    if (ImGui::Button(">|"))
        scrub_to_frame(range.second);
    ImGui::SameLine();

    // Jump to the previous / next displayed key (quarter-frame dead zone so
    // repeated clicks step instead of sticking to the current key). Key
    // times are time CODES — convert to frames before comparing against
    // cur_frame / passing to scrub_to_frame, which both live in frames.
    {
        auto keys_tc = all_displayed_keys();
        std::vector<double> keys;
        keys.reserve(keys_tc.size());
        for (double t : keys_tc)
            keys.push_back(t * tps);
        double dead = 0.25;
        auto prev =
            std::lower_bound(keys.begin(), keys.end(), cur_frame - dead);
        auto next =
            std::upper_bound(keys.begin(), keys.end(), cur_frame + dead);
        if (ImGui::Button("key<")) {
            if (prev != keys.begin())
                scrub_to_frame(*std::prev(prev));
        }
        ImGui::SameLine();
        if (ImGui::Button(">key")) {
            if (next != keys.end())
                scrub_to_frame(*next);
        }
    }
    ImGui::SameLine();

    int frame_i = (int)std::llround(cur_frame);
    ImGui::SetNextItemWidth(72);
    if (ImGui::DragInt(
            "Frame", &frame_i, 1.0f, (int)range.first, (int)range.second)) {
        scrub_to_frame((double)frame_i);
    }
    ImGui::SameLine();

    int start_i = (int)std::llround(range.first);
    int end_i = (int)std::llround(range.second);
    bool range_edited = false;
    // DragInt returns false on the release frame (imgui clears the active
    // id before the drag math), so the commit check must be a SEPARATE
    // IsItemDeactivatedAfterEdit() — combining them with && never fires.
    ImGui::SetNextItemWidth(60);
    ImGui::DragInt("Start", &start_i, 1.0f, 0, 100000);
    if (ImGui::IsItemDeactivatedAfterEdit())
        range_edited = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60);
    ImGui::DragInt("End", &end_i, 1.0f, 1, 100000);
    if (ImGui::IsItemDeactivatedAfterEdit())
        range_edited = true;
    if (range_edited)
        animation_keys::SetFrameRange(stage, start_i, end_i);
    ImGui::SameLine();
    ImGui::TextDisabled("%.0f fps", tps);
    ImGui::SameLine();

    // Auto-key toggle (Blender's record dot). Snapshot the state ONCE: the
    // toggle flips between the push and the pop, and mismatched push/pop
    // counts corrupt (or underflow) the ImGui color stack for the session.
    const bool auto_key = stage->is_auto_key();
    if (auto_key) {
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(200, 60, 40, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
    }
    if (ImGui::Button(auto_key ? "● Auto" : "○ Auto"))
        stage->set_auto_key(!auto_key);
    if (auto_key)
        ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip(
            "Auto-key: viewport navigation and transform edits author time "
            "samples at the playhead.\nOff (default): navigation is free, "
            "keyframes are only created by the key buttons.");
    }
    ImGui::SameLine();

    if (ImGui::Button("◆ Key"))
        key_target_prim();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip(
            "Key the selected prim's transform at the playhead\n(the camera "
            "when nothing is selected)");
    }
    ImGui::SameLine();
    if (ImGui::Button("◇ Del"))
        delete_selected_key();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip(
            "Delete the selected key, or the key at the playhead\nfor the "
            "selected prim's transform (the camera when nothing is "
            "selected)");
    }
}

// --- channel list (left) ---

void AnimationWidget::draw_channel_list(
    float list_w,
    float row_h,
    float ruler_h)
{
    ImGui::BeginChild(
        "##anim_channels", ImVec2(list_w, 0), ImGuiChildFlags_Borders);
    ImGui::SetScrollY(scroll_sync);

    // Header spacer aligned with the timeline ruler.
    ImGui::Dummy(ImVec2(0, ruler_h - ImGui::GetTextLineHeightWithSpacing()));
    ImGui::TextDisabled("Channels");
    ImGui::Separator();

    for (int i = 0; i < (int)rows.size(); ++i) {
        Row& row = rows[i];
        ImGui::PushID(i);
        switch (row.type) {
            case RowType::GroupHeader: {
                bool open = group_open.count(row.open_key)
                                ? group_open[row.open_key]
                                : (row.open_key != "Stage");
                std::string label = std::string(open ? "▼ " : "▶ ") + row.label;
                if (ImGui::Selectable(label.c_str())) {
                    group_open[row.open_key] = !open;
                    // Rows are only materialized by rebuild_rows() honoring
                    // these maps — without the rebuild the toggle shows no
                    // effect until some unrelated event fires one.
                    force_rebuild = true;
                    *rows_dirty = true;
                }
                break;
            }
            case RowType::PrimSummary: {
                bool open =
                    prim_open.count(row.open_key)
                        ? prim_open[row.open_key]
                        : (row.is_camera || row.prim == state->selected);
                if (ImGui::SmallButton(open ? "▼" : "▶")) {
                    prim_open[row.open_key] = !open;
                    force_rebuild = true;
                    *rows_dirty = true;
                }
                ImGui::SameLine();
                bool selected = (row.prim == state->selected);
                if (ImGui::Selectable(row.label.c_str(), selected)) {
                    state->selected = row.prim;
                    if (window)
                        window->events().emit_any("prim_selected", row.prim);
                    force_rebuild = true;
                    *rows_dirty = true;
                }
                if (row.is_camera &&
                    ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    ImGui::SetTooltip(
                        "Viewport camera — right-click its rows to key / "
                        "delete");
                }
                break;
            }
            case RowType::AttrChannel: {
                std::string label = "◦ " + row.label;
                if (ImGui::Selectable(label.c_str(), selected_channel_row == i))
                    selected_channel_row = i;
                break;
            }
        }
        ImGui::PopID();
    }

    float s = ImGui::GetScrollY();
    if (std::fabs(s - scroll_sync) > 0.5f)
        scroll_sync = s;
    ImGui::EndChild();
}

// --- timeline (right) ---

void AnimationWidget::draw_timeline(float row_h, float ruler_h)
{
    auto* dl = ImGui::GetWindowDrawList();
    double tps = animation_keys::GetTimeCodesPerSecond(stage);
    auto range = animation_keys::GetFrameRange(stage);
    double f0 = range.first;
    double f1 = std::max(range.second, range.first + 1.0);

    ImGui::PushStyleColor(
        ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_WindowBg));
    ImGui::BeginChild("##anim_timeline", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::SetScrollY(scroll_sync);

    ImVec2 cpos = ImGui::GetCursorScreenPos();
    float scroll = ImGui::GetScrollY();
    ImVec2 vtop(cpos.x, cpos.y + scroll);  // visible content top edge
    ImVec2 vbtm = ImGui::GetWindowPos() + ImGui::GetWindowSize();
    float w = ImGui::GetContentRegionAvail().x;
    double pxpf = w / (f1 - f0);
    auto x_of = [&](double frame) {
        return (float)(vtop.x + (frame - f0) * pxpf);
    };
    auto frame_of = [&](float x) { return f0 + (x - vtop.x) / pxpf; };
    auto row_at_y = [&](float y) {
        float rel = y - (vtop.y + ruler_h);
        int index = (int)std::floor(rel / row_h);
        if (index < 0 || index >= (int)rows.size())
            return -1;
        return index;
    };
    double cur_frame = stage->get_render_time().GetValue() * tps;

    float total_h = ruler_h + (float)rows.size() * row_h + row_h;

    // Interaction surface over the whole timeline area.
    ImGui::InvisibleButton(
        "##anim_tl_hit",
        ImVec2(w, total_h),
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool tl_active = ImGui::IsItemActive();
    const bool tl_hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetIO().MousePos;

    // The InvisibleButton takes left + right so the context menu can hook
    // IsItemClicked(Right), but scrubbing/dragging must only start from a
    // LEFT press — a right press entering the drag branch would retime the
    // picked key before the menu opens (and its Delete Key would then use
    // the stale ctx_time).
    if (ImGui::IsItemActivated() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        drag_start_pos = mp;
        bool in_ruler = mp.y < vtop.y + ruler_h;
        auto hit = in_ruler ? std::nullopt
                            : pick_key(mp, row_h, ruler_h, vtop, pxpf, f0, tps);
        if (in_ruler) {
            scrubbing = true;
            scrub_to_frame(frame_of(mp.x));
        }
        else if (hit) {
            selected_key = *hit;
            dragging_key = true;
        }
        else {
            selected_key.reset();
            selected_channel_row = row_at_y(mp.y);
        }
    }
    if (tl_active && scrubbing)
        scrub_to_frame(frame_of(mp.x));
    if (!tl_active) {
        if (dragging_key && selected_key && selected_key->attr) {
            // Only retime on an actual drag: the pick radius is 8px, so a
            // plain click that doesn't hit the diamond center must not
            // silently move the key by a few frames.
            if (std::fabs(mp.x - drag_start_pos.x) >
                ImGui::GetIO().MouseDragThreshold) {
                double new_frame = frame_of(mp.x);
                animation_keys::MoveKey(
                    stage,
                    selected_key->attr,
                    selected_key->time,
                    new_frame / tps);
                selected_key->time =
                    animation_keys::SnapToFrame(stage, new_frame / tps);
                force_rebuild = true;
                *rows_dirty = true;
                if (window)
                    window->events().emit_any("keyframes_changed", std::any());
            }
        }
        scrubbing = false;
        dragging_key = false;
    }

    // Delete the picked key without opening a menu.
    if (tl_hovered && selected_key &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
         ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
        delete_selected_key();
    }

    // Right-click context menu.
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        auto hit = pick_key(mp, row_h, ruler_h, vtop, pxpf, f0, tps);
        int ri = row_at_y(mp.y);
        if (hit) {
            ctx_hit = CtxHit::Key;
            ctx_attr = hit->attr;
            ctx_time = hit->time;
            ctx_prim = hit->attr.GetPath().GetPrimPath();
        }
        else if (ri >= 0 && rows[ri].type == RowType::AttrChannel) {
            ctx_hit = CtxHit::ChannelRow;
            ctx_attr = rows[ri].attr;
            ctx_prim = rows[ri].prim;
        }
        else if (ri >= 0 && rows[ri].type == RowType::PrimSummary) {
            ctx_hit = CtxHit::PrimRow;
            ctx_attr = pxr::UsdAttribute();
            ctx_prim = rows[ri].prim;
        }
        else {
            ctx_hit = CtxHit::None;
        }
        ctx_prim_is_camera = false;
        for (auto& p : stage->get_scene_cameras()) {
            if (p == ctx_prim) {
                ctx_prim_is_camera = true;
                break;
            }
        }
        ImGui::OpenPopup("##anim_ctx");
    }
    if (ImGui::BeginPopup("##anim_ctx")) {
        if (ctx_hit == CtxHit::Key) {
            if (ImGui::MenuItem("Delete Key")) {
                if (animation_keys::DeleteKeyAt(
                        stage, ctx_attr, pxr::UsdTimeCode(ctx_time))) {
                    if (window)
                        window->events().emit_any(
                            "keyframes_changed", std::any());
                }
                selected_key.reset();
                force_rebuild = true;
                *rows_dirty = true;
            }
        }
        else if (ctx_hit == CtxHit::ChannelRow || ctx_hit == CtxHit::PrimRow) {
            if (ImGui::MenuItem("Insert Key at Playhead")) {
                // Cameras key like any other prim (a locked camera already
                // carries the live view pose authored by the lock).
                animation_keys::InsertTransformKey(
                    stage, ctx_prim, stage->get_render_time());
                if (window)
                    window->events().emit_any("keyframes_changed", std::any());
                force_rebuild = true;
                *rows_dirty = true;
            }
        }
        ImGui::EndPopup();
    }

    // --- drawing ---

    double label_step = pick_label_step(pxpf);

    // Frame grid.
    for (double fr = std::ceil(f0 / label_step) * label_step; fr <= f1;
         fr += label_step) {
        float x = x_of(fr);
        dl->AddLine(
            ImVec2(x, vtop.y + ruler_h),
            ImVec2(x, vtop.y + total_h),
            IM_COL32(255, 255, 255, 16));
    }

    // Row stripes and keys.
    bool any_key = false;
    for (int i = 0; i < (int)rows.size(); ++i) {
        const Row& row = rows[i];
        float y0 = vtop.y + ruler_h + (float)i * row_h;
        float cy = y0 + row_h * 0.5f;

        if (i % 2 == 0) {
            dl->AddRectFilled(
                ImVec2(vtop.x, y0),
                ImVec2(vtop.x + w, y0 + row_h),
                IM_COL32(255, 255, 255, 10));
        }

        if (row.type == RowType::PrimSummary) {
            // Summary rows: small vertical bars per key (Blender's
            // aggregated long-key look).
            for (double t : row.keys) {
                float x = x_of(t * tps);
                dl->AddRectFilled(
                    ImVec2(x - 4, y0 + 3),
                    ImVec2(x + 4, y0 + row_h - 3),
                    kKeyFill);
                dl->AddRect(
                    ImVec2(x - 4, y0 + 3),
                    ImVec2(x + 4, y0 + row_h - 3),
                    kKeyBorder);
                any_key = true;
            }
        }
        else if (row.type == RowType::AttrChannel) {
            // Connector line between the first and last key.
            if (row.keys.size() >= 2) {
                dl->AddLine(
                    ImVec2(x_of(row.keys.front() * tps), cy),
                    ImVec2(x_of(row.keys.back() * tps), cy),
                    kConnector,
                    2.0f);
            }
            for (double t : row.keys) {
                float x = x_of(t * tps);
                bool sel = selected_key && selected_key->attr == row.attr &&
                           selected_key->time == t;
                draw_diamond(
                    dl,
                    ImVec2(x, cy),
                    sel ? 7.5f : 6.5f,
                    sel ? kKeySelFill : kKeyFill,
                    sel ? kKeySelBorder : kKeyBorder);
                any_key = true;
            }
        }
    }

    // Ruler.
    dl->AddRectFilled(
        vtop,
        ImVec2(vtop.x + w, vtop.y + ruler_h),
        ImGui::GetColorU32(ImGuiCol_MenuBarBg));
    dl->AddLine(
        ImVec2(vtop.x, vtop.y + ruler_h),
        ImVec2(vtop.x + w, vtop.y + ruler_h),
        ImGui::GetColorU32(ImGuiCol_Border));
    for (double fr = std::ceil(f0 / label_step) * label_step; fr <= f1;
         fr += label_step) {
        float x = x_of(fr);
        dl->AddLine(
            ImVec2(x, vtop.y + ruler_h - 6),
            ImVec2(x, vtop.y + ruler_h),
            IM_COL32(255, 255, 255, 90));
        char label[16];
        snprintf(label, sizeof(label), "%.0f", fr);
        dl->AddText(
            ImVec2(x + 3, vtop.y + 2), IM_COL32(180, 180, 180, 220), label);
    }

    // Playhead.
    {
        float px = x_of(cur_frame);
        if (px >= vtop.x && px <= vtop.x + w) {
            dl->AddLine(
                ImVec2(px, vtop.y), ImVec2(px, vbtm.y), kPlayhead, 2.0f);
            dl->AddTriangleFilled(
                ImVec2(px - 6, vtop.y + 2),
                ImVec2(px + 6, vtop.y + 2),
                ImVec2(px, vtop.y + ruler_h - 2),
                kPlayhead);
        }
    }

    // Key-drag ghost.
    if (dragging_key && tl_active && selected_key) {
        double ghost_frame =
            animation_keys::SnapToFrame(stage, frame_of(mp.x) / tps);
        float gx = x_of(ghost_frame * tps);
        float gy = vtop.y + ruler_h + std::max(0, row_at_y(mp.y)) * row_h +
                   row_h * 0.5f;
        dl->AddLine(
            ImVec2(gx, vtop.y + ruler_h),
            ImVec2(gx, vbtm.y),
            IM_COL32(244, 136, 48, 110),
            1.0f);
        draw_diamond(dl, ImVec2(gx, gy), 8.0f, kKeySelFill, kKeySelBorder);
    }

    if (!any_key) {
        const char* hint = "No keyframes — ◆ Key writes one at the playhead";
        ImVec2 ts = ImGui::CalcTextSize(hint);
        dl->AddText(
            ImVec2(
                vtop.x + w * 0.5f - ts.x * 0.5f,
                vtop.y + ruler_h + row_h * 1.5f),
            IM_COL32(160, 160, 160, 200),
            hint);
    }

    float s = ImGui::GetScrollY();
    if (std::fabs(s - scroll_sync) > 0.5f)
        scroll_sync = s;
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

RUZINO_NAMESPACE_CLOSE_SCOPE
