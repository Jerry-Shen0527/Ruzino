#pragma once

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "GUI/ImGuizmo.h"
#include "GUI/widget.h"
#include "camera/camera_rig.hpp"
#include "nvrhi/nvrhi.h"
#include "pxr/base/gf/frustum.h"
#include "pxr/base/tf/token.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usdImaging/usdImagingGL/engine.h"
#include "stage/stage.hpp"
#include "widgets/api.h"
#include "widgets/usdtree/usd_fileviewer.h"
#include "widgets/usdview/ruzino_engine.h"

struct PickEvent;
RUZINO_NAMESPACE_OPEN_SCOPE
class BaseCamera;
class FreeCamera;
class NodeTree;

struct UsdviewEnginePrivateData;

class USDVIEW_WIDGET_API UsdviewEngine final : public IWidget {
   public:
    // The viewport renders the Stage-owned view camera (get_camera_rig());
    // raw input is forwarded into it between ticks, pose/lock/playback run
    // in Stage::tick.
    explicit UsdviewEngine(Stage* stage);
    void ChooseRenderer(
        const pxr::TfTokenVector& available_renderers,
        unsigned i);

    std::string GetCurrentRenderer() const;
    ~UsdviewEngine() override;
    bool BuildUI() override;
    void SetEditMode(bool editing);
    bool borderless() override
    {
        return true;
    }

    const void* emit_create_renderer_ui_control();
    pxr::VtValue get_renderer_setting(const pxr::TfToken& id) const;
    void set_renderer_setting(
        const pxr::TfToken& id,
        const pxr::VtValue& value);
    void finish_render();

   protected:
    ImGuiWindowFlags GetWindowFlag() override;
    const char* GetWindowName() override;
    std::string GetWindowUniqueName() override;

   private:
    // Broadcast the latest brush state / pick event to all subscribers on the
    // window->events() bus. Called from the mouse callbacks after the state
    // members are updated. See GUI/viewport_events.h.
    void emit_brush_state();
    void emit_pick_event(const std::shared_ptr<PickEvent>& event);

    void RenderBackBufferResized(float x, float y);

    enum class CamType { First, Third };
    struct Status {
        CamType cam_type = CamType::Third;  // mirrors the rig's mode
        unsigned renderer_id = 0;
    } engine_status;

    bool is_editing_ = false;
    bool is_active = false;
    bool is_hovered = false;

    bool left_mouse_pressed = false;

    // Stage-owned view camera rig (pose, lock, lens). Not owned: survives
    // viewport close/reopen.
    camera::CameraRig* rig_ = nullptr;

    std::unique_ptr<RuzinoEngine> renderer_;
    pxr::UsdImagingGLRenderParams _renderParams;
    pxr::GfVec2i render_buffer_size_;

    Stage* stage_;
    pxr::HgiUniquePtr hgi;
    std::vector<uint8_t> texture_data_;
    const void* renderer_ui_control = nullptr;
    bool first_draw = true;
    pxr::TfHashMap<pxr::TfToken, pxr::VtValue, pxr::TfHash> settings;
    nvrhi::TextureHandle persistent_texture;
    nvrhi::CommandListHandle command_list_;
    ImVec2 cached_viewport_pos_ = ImVec2(0, 0);
    ImVec2 cached_viewport_size_ = ImVec2(0, 0);

    void DrawMenuBar();
    void OnFrame(float delta_time);
    void time_controller();

    static void CreateGLContext();

    // Sync engine_status.cam_type from the rig (mode switches come through
    // the menu / Stage API).
    void sync_cam_type_from_rig();

   protected:
    bool JoystickButtonUpdate(int button, bool pressed) override;
    bool JoystickAxisUpdate(int axis, float value) override;
    bool KeyboardUpdate(int key, int scancode, int action, int mods) override;
    bool MousePosUpdate(double xpos, double ypos) override;
    bool MouseScrollUpdate(double xoffset, double yoffset) override;
    bool MouseButtonUpdate(int button, int action, int mods) override;
    void Animate(float elapsed_time_seconds) override;

    void copy_to_presentation();
    std::unique_ptr<UsdviewEnginePrivateData> data_;

    float timecode = 0;
    pxr::UsdTimeCode last_render_time_ = pxr::UsdTimeCode(0.0);

    // Selection highlight support
    bool selection_event_subscribed_ = false;
    void subscribe_to_selection_events();
    void on_prim_selected(const pxr::SdfPath& path);
    pxr::SdfPath current_selected_path_;  // Track current selection
    // Lifetime marker for the event-bus subscription: the bus has no
    // unsubscribe, so the callback captures a weak_ref to this and no-ops
    // once the widget (the marker's only strong owner) is destroyed.
    std::shared_ptr<bool> lifetime_marker_ = std::make_shared<bool>(false);

    // Live viewport frustum: lens from the LOCKED scene camera when locked,
    // else the rig's own lens; the transform always comes from the rig's
    // live navigation pose. Also fixes the aspect ratio to the render
    // buffer.
    pxr::GfFrustum live_camera_frustum(pxr::UsdTimeCode time);

    // Blender-style padlock overlay on the render frame: toggles the camera
    // lock (lock to the main scene camera / unlock). Drawn by hand on the
    // window drawlist — the build has no icon font.
    void DrawCameraLockOverlay(
        const ImVec2& viewport_pos,
        const ImVec2& viewport_size);

    // Cached frustum for raycast during camera switching
    pxr::GfFrustum cached_frustum_;

    // Brush stroke capture state
    bool brush_mode_ = false;
    bool is_drawing_ = false;
    double stroke_start_time_ = 0.0;

    // Brush tool state. Updated by the mouse callbacks and broadcast to
    // subscribers via emit_brush_state() (see GUI/viewport_events.h).
    glm::vec3 brush_point_ = glm::vec3(0.0f);
    float brush_time_ = 0.0f;
    bool brush_active_ = false;
    bool brush_new_point_ = false;

    glm::vec3 pick_world_pos(double screen_x, double screen_y);
    glm::vec3 screen_to_world(double screen_x, double screen_y);

    // ImGuizmo state
    ImGuizmo::OPERATION gizmo_operation_ = ImGuizmo::TRANSLATE;
    ImGuizmo::MODE gizmo_mode_ = ImGuizmo::WORLD;
    bool gizmo_use_snap_ = false;
    float gizmo_snap_[3] = { 1.0f, 1.0f, 1.0f };
    float view_manipulate_size_ = 128.0f;

    void DrawGizmo(const ImVec2& viewport_pos, const ImVec2& viewport_size);
    void DrawViewManipulate(
        const ImVec2& viewport_pos,
        const ImVec2& viewport_size);
};
RUZINO_NAMESPACE_CLOSE_SCOPE
