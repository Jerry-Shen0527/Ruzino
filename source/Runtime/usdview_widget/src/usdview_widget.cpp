#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include "widgets/usdview/usdview_widget.hpp"

#include <pxr/imaging/hd/driver.h>
#include <spdlog/spdlog.h>

#include <any>

#include "GCore/geom_payload.hpp"
#include "GUI/viewport_events.h"
#include "GUI/window.h"
#include "RHI/Hgi/desc_conversion.hpp"
#include "RHI/rhi.hpp"
#include "camera/free_camera.hpp"
#include "camera/keycodes.h"
#include "character/character_controller.h"
#include "imgui.h"
#include "nvrhi/nvrhi.h"
#include "pxr/base/gf/camera.h"
#include "pxr/base/gf/frustum.h"
#include "pxr/imaging/glf/drawTarget.h"
#include "pxr/imaging/hdx/tokens.h"
#include "pxr/imaging/hgi/blitCmds.h"
#include "pxr/imaging/hgi/blitCmdsOps.h"
#include "pxr/imaging/hgi/tokens.h"
#include "pxr/pxr.h"
#include "pxr/usd/sdf/types.h"
#include "pxr/usd/usd/editContext.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/boundable.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "pxr/usdImaging/usdImagingGL/engine.h"
#include "view_manipulator.h"
#include "widgets/animation/animation_keys.h"

RUZINO_NAMESPACE_OPEN_SCOPE
class NodeTree;

struct UsdviewEnginePrivateData {
    nvrhi::TextureHandle nvrhi_texture = nullptr;
    nvrhi::StagingTextureHandle staging = nullptr;
    nvrhi::Format present_format = nvrhi::Format::RGBA32_FLOAT;
};

UsdviewEngine::UsdviewEngine(Stage* stage) : stage_(stage)
{
    data_ = std::make_unique<UsdviewEnginePrivateData>();
    // Initialize OpenGL context using WGL
    CreateGLContext();
    GarchGLApiLoad();
    pxr::UsdImagingGLEngine::Parameters params;
    params.allowAsynchronousSceneProcessing = true;

    hgi = pxr::Hgi::CreateNamedHgi(pxr::HgiTokens->OpenGL);
    pxr::HdDriver hdDriver;
    hdDriver.name = pxr::HgiTokens->renderDriver;
    hdDriver.driver = pxr::VtValue(hgi.get());
    params.driver = hdDriver;

    renderer_ = std::make_unique<RuzinoEngine>(params, stage_->get_usd_stage());

    renderer_->SetEnablePresentation(false);

    // The view camera is Stage-owned editor state (CameraRig, persisted on
    // the hidden /metadata/ViewCamera prim) — no /FreeCamera prim to load
    // or create here. This widget forwards raw input into it and renders
    // its live pose; animation/lock logic runs in Stage::tick.
    rig_ = &stage_->get_camera_rig();
    sync_cam_type_from_rig();
    auto plugins = renderer_->GetRendererPlugins();

    // Default to the hd_RUZINO renderer when available; fall back to the
    // first plugin (Storm) otherwise.
    unsigned default_renderer = 0;
    for (unsigned i = 0; i < plugins.size(); ++i) {
        if (plugins[i].GetString() == "Hd_RUZINO_RendererPlugin") {
            default_renderer = i;
            break;
        }
    }
    ChooseRenderer(plugins, default_renderer);

    // Set selection highlight color to bright orange
    renderer_->SetSelectionColor(pxr::GfVec4f(1.0f, 0.7f, 0.0f, 1.0f));
}

void UsdviewEngine::ChooseRenderer(
    const pxr::TfTokenVector& available_renderers,
    unsigned i)
{
    renderer_->SetRendererPlugin(available_renderers[i]);
    spdlog::info(
        "Switching to renderer {}", available_renderers[i].GetString().c_str());

    if (available_renderers[i].GetString() == "Hd_RUZINO_RendererPlugin") {
        renderer_ui_control =
            renderer_->GetRendererSetting(pxr::TfToken("RenderNodeSystem"))
                .Get<const void*>();
    }

    renderer_->SetEnablePresentation(false);
    data_->nvrhi_texture = nullptr;

    this->engine_status.renderer_id = i;

    // Set selection color for the new renderer
    renderer_->SetSelectionColor(pxr::GfVec4f(1.0f, 0.7f, 0.0f, 1.0f));
}

std::string UsdviewEngine::GetCurrentRenderer() const
{
    auto plugins = renderer_->GetRendererPlugins();
    return plugins[engine_status.renderer_id].GetString();
}

void UsdviewEngine::sync_cam_type_from_rig()
{
    engine_status.cam_type =
        rig_ && rig_->mode() == camera::CameraMode::FirstPerson
            ? CamType::First
            : CamType::Third;
}

void UsdviewEngine::DrawMenuBar()
{
    ImGui::BeginMenuBar();
    if (ImGui::BeginMenu("Camera")) {
        if (ImGui::BeginMenu("Camera Type")) {
            if (ImGui::MenuItem(
                    "First Personal",
                    0,
                    this->engine_status.cam_type == CamType::First)) {
                if (engine_status.cam_type != CamType::First && rig_) {
                    rig_->set_mode(camera::CameraMode::FirstPerson);
                    sync_cam_type_from_rig();
                }
            }
            if (ImGui::MenuItem(
                    "Third Personal",
                    0,
                    this->engine_status.cam_type == CamType::Third)) {
                if (engine_status.cam_type != CamType::Third && rig_) {
                    // Find a smart orbit target by raycasting from screen
                    // center before switching (the rig's set_mode derives
                    // one 10 units ahead otherwise).
                    using namespace pxr;
                    GfVec3d target;
                    double distance = 10.0;
                    auto current_pos = rig_->camera()->GetPosition();
                    auto current_dir = rig_->camera()->GetDir();

                    GfVec3d hit_point;
                    GfVec3d hit_normal;
                    SdfPath hit_path;
                    SdfPath instancer;
                    int hit_instance_index;
                    HdInstancerContext instancer_context;

                    auto narrowed = cached_frustum_.ComputeNarrowedFrustum(
                        GfVec2d(0.0, 0.0),
                        GfVec2d(
                            1.0 / render_buffer_size_[0],
                            1.0 / render_buffer_size_[1]));

                    UsdPrim root = stage_->get_usd_stage()->GetPseudoRoot();
                    if (renderer_->TestIntersection(
                            narrowed.ComputeViewMatrix(),
                            narrowed.ComputeProjectionMatrix(),
                            root,
                            _renderParams,
                            &hit_point,
                            &hit_normal,
                            &hit_path,
                            &instancer,
                            &hit_instance_index,
                            &instancer_context)) {
                        target = hit_point;
                        distance = (hit_point - current_pos).GetLength();
                    }
                    else {
                        // No hit, use default: 10 units in front
                        target = current_pos + current_dir * 10.0;
                    }

                    rig_->set_mode(camera::CameraMode::ThirdPerson);
                    if (auto* third = rig_->third_person()) {
                        third->SetTargetPosition(target);
                        third->SetDistance(distance);
                        double azimuth, elevation, length;
                        third->CartesianToSpherical(
                            -current_dir, azimuth, elevation, length);
                        third->SetRotation(azimuth, elevation);
                        third->SavePose();
                    }
                    sync_cam_type_from_rig();
                }
            }
            ImGui::EndMenu();
        }

        // Scene-driven follow camera: toggles the same attribute demo
        // scenes author, so the choice survives reloads. Lives on the rig's
        // hidden /metadata prim now.
        {
            std::string follow_path =
                rig_ ? rig_->follow_target_string() : std::string();
            bool following = !follow_path.empty();
            if (ImGui::MenuItem("Follow Character", nullptr, following, true)) {
                if (following) {
                    rig_->set_follow_target_string(std::string());
                }
                else {
                    auto target = character::find_first_character_path(
                        stage_->get_usd_stage());
                    rig_->set_follow_target_string(target.GetString());
                }
            }
        }

        // Camera lock (Blender's lock-camera-to-view): locked, navigation
        // authors the camera (auto-key gates samples vs. static default);
        // its keyed animation drives the view. Unlocked, the free camera
        // never touches scene cameras.
        if (ImGui::BeginMenu("Lock To Camera")) {
            auto cameras = stage_->get_scene_cameras();
            if (cameras.empty()) {
                ImGui::MenuItem("(no scene cameras)", nullptr, false, false);
            }
            for (auto& path : cameras) {
                bool selected = rig_ && rig_->locked_to() == path;
                if (ImGui::MenuItem(
                        path.GetName().c_str(), nullptr, selected)) {
                    rig_->lock_to(path);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(
                    "Unlock", nullptr, false, rig_ && rig_->locked())) {
                rig_->unlock();
            }
            ImGui::EndMenu();
        }
        {
            bool locked = rig_ && rig_->locked();
            if (ImGui::MenuItem(
                    "Create Camera From View", nullptr, false, !locked)) {
                stage_->create_camera_from_view();  // also locks the rig
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                ImGui::SetTooltip(
                    "Create a scene camera at the current view, mark it "
                    "main and lock to it.\nUnlock first to create another "
                    "one.");
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Renderer")) {
        if (ImGui::BeginMenu("Select Renderer")) {
            auto available_renderers = renderer_->GetRendererPlugins();
            for (unsigned i = 0; i < available_renderers.size(); ++i) {
                if (ImGui::MenuItem(
                        available_renderers[i].GetText(),
                        0,
                        this->engine_status.renderer_id == i)) {
                    if (this->engine_status.renderer_id != i) {
                        ChooseRenderer(available_renderers, i);
                        renderer_->SetRenderBufferSize(render_buffer_size_);
                        renderer_->SetRenderViewport(
                            pxr::GfVec4d{ 0.0,
                                          0.0,
                                          double(render_buffer_size_[0]),
                                          double(render_buffer_size_[1]) });
                    }
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Gizmo")) {
        ImGui::Text("Operation");
        if (ImGui::RadioButton(
                "Translate (T)", gizmo_operation_ == ImGuizmo::TRANSLATE)) {
            gizmo_operation_ = ImGuizmo::TRANSLATE;
        }
        if (ImGui::RadioButton(
                "Rotate (E)", gizmo_operation_ == ImGuizmo::ROTATE)) {
            gizmo_operation_ = ImGuizmo::ROTATE;
        }
        if (ImGui::RadioButton(
                "Scale (R)", gizmo_operation_ == ImGuizmo::SCALE)) {
            gizmo_operation_ = ImGuizmo::SCALE;
        }
        ImGui::Separator();

        if (gizmo_operation_ != ImGuizmo::SCALE) {
            ImGui::Text("Mode");
            if (ImGui::RadioButton("Local", gizmo_mode_ == ImGuizmo::LOCAL)) {
                gizmo_mode_ = ImGuizmo::LOCAL;
            }
            if (ImGui::RadioButton("World", gizmo_mode_ == ImGuizmo::WORLD)) {
                gizmo_mode_ = ImGuizmo::WORLD;
            }
            ImGui::Separator();
        }

        ImGui::Checkbox("Use Snap", &gizmo_use_snap_);
        if (gizmo_use_snap_) {
            switch (gizmo_operation_) {
                case ImGuizmo::TRANSLATE:
                    ImGui::InputFloat3("Snap", gizmo_snap_);
                    break;
                case ImGuizmo::ROTATE:
                    ImGui::InputFloat("Angle Snap", &gizmo_snap_[0]);
                    break;
                case ImGuizmo::SCALE:
                    ImGui::InputFloat("Scale Snap", &gizmo_snap_[0]);
                    break;
            }
        }

        ImGui::Separator();
        ImGui::SliderFloat(
            "View Manipulator Size", &view_manipulate_size_, 64.0f, 256.0f);

        ImGui::EndMenu();
    }

    // Brush mode toggle
    if (ImGui::BeginMenu("Brush")) {
        if (ImGui::MenuItem("Brush Mode (B)", "B", brush_mode_)) {
            brush_mode_ = !brush_mode_;
            is_drawing_ = false;
            brush_new_point_ = false;
        }
        ImGui::EndMenu();
    }

    // Brush mode indicator
    if (brush_mode_) {
        ImGui::SameLine(ImGui::GetWindowWidth() - 120);
        ImGui::TextColored(ImVec4(1, 0.7f, 0, 1), "[BRUSH MODE]");
    }

    ImGui::EndMenuBar();
}

void UsdviewEngine::copy_to_presentation()
{
    // Since Hgi and nvrhi vulkan are on different Vulkan instances and we
    // don't
    // want to modify Hgi's external information definition, we need to do a
    // CPU read back to send the information to nvrhi.

    auto hgi_texture = renderer_->GetAovTexture(pxr::HdAovTokens->color);
    if (hgi_texture) {
        auto hgi_desc = hgi_texture->GetDescriptor();
        nvrhi::TextureDesc tex_desc = RHI::ConvertToNvrhiTextureDesc(hgi_desc);
        tex_desc.keepInitialState = true;
        tex_desc.initialState = nvrhi::ResourceStates::CopyDest;

        // Calculate buffer size based on actual format
        size_t bytes_per_pixel =
            RHI::calculate_bytes_per_pixel(tex_desc.format);
        size_t required_size =
            hgi_desc.dimensions[0] * hgi_desc.dimensions[1] * bytes_per_pixel;

        if (texture_data_.size() != required_size) {
            texture_data_.resize(required_size);
            data_->nvrhi_texture =
                nullptr;  // Force recreation with correct size
        }

        pxr::HgiBlitCmdsUniquePtr blitCmds = hgi->CreateBlitCmds();
        pxr::HgiTextureGpuToCpuOp copyOp;
        copyOp.gpuSourceTexture = hgi_texture;
        copyOp.cpuDestinationBuffer = texture_data_.data();
        copyOp.destinationBufferByteSize = texture_data_.size();
        blitCmds->CopyTextureGpuToCpu(copyOp);

        hgi->SubmitCmds(
            blitCmds.get(), pxr::HgiSubmitWaitTypeWaitUntilCompleted);
        if (!data_->nvrhi_texture) {
            std::tie(data_->nvrhi_texture, data_->staging) =
                RHI::load_texture(tex_desc, texture_data_.data());
        }
        else {
            RHI::write_texture(
                data_->nvrhi_texture.Get(),
                data_->staging.Get(),
                texture_data_.data());
        }
    }
}

void UsdviewEngine::OnFrame(float delta_time)
{
    if (first_draw) {
        first_draw = false;
        return;
    }

    // Handle Gizmo operation shortcuts (T, E, R)
    if (is_active) {
        if (ImGui::IsKeyPressed(ImGuiKey_T)) {
            gizmo_operation_ = ImGuizmo::TRANSLATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_E)) {
            gizmo_operation_ = ImGuizmo::ROTATE;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_R)) {
            gizmo_operation_ = ImGuizmo::SCALE;
        }
    }

    DrawMenuBar();

    auto previous = data_->nvrhi_texture.Get();

    using namespace pxr;

    // Use the current render time for camera query
    UsdTimeCode current_render_time = stage_->get_render_time();

    GfFrustum frustum = live_camera_frustum(current_render_time);

    GfMatrix4d projectionMatrix = frustum.ComputeProjectionMatrix();
    GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();

    renderer_->SetCameraState(viewMatrix, projectionMatrix);

    // Cache frustum for raycast during camera switching
    cached_frustum_ = frustum;

    // Update third person camera's view information (for proper panning)
    if (engine_status.cam_type == CamType::Third && rig_) {
        if (auto* third_camera = rig_->third_person()) {
            third_camera->SetView(frustum);
        }
    }

    _renderParams.enableLighting = true;
    _renderParams.enableSceneMaterials = true;
    _renderParams.showRender = true;
    if (engine_status.renderer_id == 0)
        _renderParams.highlight = true;
    else
        _renderParams.highlight = false;
    // Ensure we render using the current stage time, match what the Gizmo is
    // using Re-use variable defined above
    if (current_render_time.IsDefault())
        _renderParams.frame = pxr::UsdTimeCode::Default();
    else
        _renderParams.frame = current_render_time;

    _renderParams.drawMode = UsdImagingGLDrawMode::DRAW_WIREFRAME_ON_SURFACE;
    _renderParams.colorCorrectionMode = pxr::HdxColorCorrectionTokens->disabled;

    _renderParams.clearColor = GfVec4f(1.f, 1.f, 1.f, 1.f);
    // _renderParams.clearColor = GfVec4f(0.2f, 0.2f, 0.2f, 1.f);

    // Clipping planes come from the rig's lens (or the locked camera's
    // lens through live_camera_frustum's override) — not from a USD camera
    // prim anymore.
    if (rig_) {
        const auto& planes = rig_->camera()->lens().GetClippingPlanes();
        for (size_t i = 0; i < planes.size() && i < 6; ++i) {
            _renderParams.clipPlanes[i] = planes[i];
        }
    }

    GlfSimpleLightVector lights;

    if (engine_status.renderer_id == 0) {
        lights = GlfSimpleLightVector(1);
        auto cam_pos = frustum.GetPosition();
        lights[0].SetPosition(
            GfVec4f{ float(cam_pos[0]),
                     float(cam_pos[1]),
                     float(cam_pos[2]),
                     1.0f });
        lights[0].SetAmbient(GfVec4f(0.8, 0.8, 0.8, 1));
        lights[0].SetDiffuse(GfVec4f(1.0f));
        lights[0].SetSpecular(GfVec4f(0.0f));
    }
    GlfSimpleMaterial material;
    float kA = 6.8f;
    float kS = 0.4f;
    float shiness = 0.8f;
    material.SetDiffuse(GfVec4f(kA, kA, kA, 1.0f));
    material.SetSpecular(GfVec4f(kS, kS, kS, 1.0f));
    material.SetShininess(shiness);
    GfVec4f sceneAmbient = { 1.0, 1.0, 1.0, 1.0 };
    renderer_->SetLightingState(lights, material, sceneAmbient);
    renderer_->SetRendererAov(HdAovTokens->color);

    for (auto&& setting : settings) {
        renderer_->SetRendererSetting(setting.first, setting.second);
    }

    UsdPrim root = stage_->get_usd_stage()->GetPseudoRoot();

    // First try is there a hack?
    renderer_->Render(root, _renderParams);

    auto imgui_frame_size =
        ImVec2(render_buffer_size_[0], render_buffer_size_[1]);

    ImGui::BeginChild("ViewPort", imgui_frame_size, 0, ImGuiWindowFlags_NoMove);

    if (data_->nvrhi_texture.Get()) {
        persistent_texture = data_->nvrhi_texture;
        ImGui::Image(
            reinterpret_cast<ImTextureID>(persistent_texture.Get()),
            imgui_frame_size,
            ImVec2(0.0f, 1.0f),
            ImVec2(1.0f, 0.0f));
    }
    // else {
    //     spdlog::warn("No image!");
    // }
    is_active = ImGui::IsWindowFocused();
    is_hovered = ImGui::IsItemHovered();

    // Save the viewport rect for Gizmo and ViewManipulate
    ImVec2 viewport_pos = ImGui::GetItemRectMin();
    ImVec2 viewport_size = ImGui::GetItemRectSize();
    cached_viewport_pos_ = viewport_pos;
    cached_viewport_size_ = viewport_size;

    // Set ImGuizmo rect early so IsOver/IsViewManipulateHovered checks use
    // correct coordinates
    ImGuizmo::SetRect(
        viewport_pos.x, viewport_pos.y, viewport_size.x, viewport_size.y);

    // Prevent picking if Gizmo is being hovered/used
    bool gizmo_hovered =
        ImGuizmo::IsOver() || ImGuizmo::IsViewManipulateHovered();

    // Key Fix: If we are hovering the viewport but NOT the gizmo/manipulator,
    // tell ImGui we don't want to capture the mouse. This allows the
    // application to process picking (which usually checks !WantCaptureMouse).
    // If we ARE hovering the gizmo, we leave WantCaptureMouse as true (default
    // for window) so ImGui/ImGuizmo handles the input.
    if (is_hovered && !gizmo_hovered) {
        ImGui::GetIO().WantCaptureMouse = false;
    }

    if (gizmo_hovered) {
        if (left_mouse_pressed)
            spdlog::info("Picking blocked because Gizmo is hovered");
        left_mouse_pressed = false;
    }

    // Left click picking
    if (left_mouse_pressed && is_hovered) {
        left_mouse_pressed = false;  // Reset flag

        auto mouse_pos_rel = ImGui::GetMousePos() - ImGui::GetItemRectMin();

        // Normalize the mouse position to be in the range [0, 1]
        ImVec2 mousePosNorm = ImVec2(
            mouse_pos_rel.x / render_buffer_size_[0],
            mouse_pos_rel.y / render_buffer_size_[1]);

        // Convert to NDC coordinates
        ImVec2 mousePosNDC =
            ImVec2(mousePosNorm.x * 2.0f - 1.0f, 1.0f - mousePosNorm.y * 2.0f);

        spdlog::info(
            "Mouse Position NDC: (%.2f, %.2f)", mousePosNDC.x, mousePosNDC.y);

        using namespace pxr;
        UsdPrim root = stage_->get_usd_stage()->GetPseudoRoot();

        GfVec3d point;
        GfVec3d normal;
        SdfPath path;
        SdfPath instancer;
        HdInstancerContext outInstancerContext;
        int outHitInstanceIndex;

        auto narrowed = frustum.ComputeNarrowedFrustum(
            { mousePosNDC[0], mousePosNDC[1] },
            { 1.0 / render_buffer_size_[0], 1.0 / render_buffer_size_[1] });
        if (renderer_->TestIntersection(
                narrowed.ComputeViewMatrix(),
                narrowed.ComputeProjectionMatrix(),
                root,
                _renderParams,
                &point,
                &normal,
                &path,
                &instancer,
                &outHitInstanceIndex,
                &outInstancerContext)) {
            // Create and store the pick event

#ifdef GEOM_USD_EXTENSION
            auto pick_event = std::make_shared<PickEvent>(
                glm::vec3(point[0], point[1], point[2]),
                glm::vec3(normal[0], normal[1], normal[2]),
                path,
                instancer);
            emit_pick_event(pick_event);
#endif

            spdlog::info("Picked prim " + path.GetAsString());
            spdlog::info(
                "Picked point: (%.2f, %.2f, %.2f)",
                point[0],
                point[1],
                point[2]);

            // Emit viewport pick event to notify the Stage Viewer panel
            if (window) {
                window->events().emit_any("viewport_prim_picked", path);
            }

            // Also update our own selection
            on_prim_selected(path);
        }
        else {
            // Clicked on nothing (infinity), clear selection
            on_prim_selected(pxr::SdfPath());
            if (window) {
                window->events().emit_any(
                    "viewport_prim_picked", pxr::SdfPath());
            }
        }
    }

    // Draw ViewManipulate first (always visible)
    DrawViewManipulate(viewport_pos, viewport_size);

    // Draw Gizmo for selected object
    DrawGizmo(viewport_pos, viewport_size);

    // Camera-lock padlock overlay (top-left, drawn last = on top)
    DrawCameraLockOverlay(viewport_pos, viewport_size);

    //// Update bounding box for selected prim to match current animation
    //// time/transform
    // if (!current_selected_path_.IsEmpty()) {
    //     auto prim =
    //         stage_->get_usd_stage()->GetPrimAtPath(current_selected_path_);
    //     if (prim && prim.IsA<pxr::UsdGeomBoundable>()) {
    //         pxr::UsdGeomBoundable boundable(prim);
    //         pxr::VtArray<pxr::GfVec3f> extent;
    //         if (boundable.GetExtentAttr().Get(&extent) && extent.size() == 2)
    //         {
    //             pxr::GfRange3d range(
    //                 pxr::GfVec3d(extent[0][0], extent[0][1], extent[0][2]),
    //                 pxr::GfVec3d(extent[1][0], extent[1][1], extent[1][2]));

    //            pxr::UsdGeomXformable xformable(prim);
    //            pxr::GfMatrix4d xform;
    //            bool reset;
    //            // Use RENDER time to match viewport
    //            xformable.GetLocalTransformation(
    //                &xform, &reset, stage_->get_render_time());

    //            // Update the first bbox (assuming single selection for now)
    //            if (!_renderParams.bboxes.empty()) {
    //                _renderParams.bboxes[0] = pxr::GfBBox3d(range, xform);
    //            }
    //            else {
    //                _renderParams.bboxes.push_back(pxr::GfBBox3d(range,
    //                xform));
    //            }
    //        }
    //    }
    //}

    ImGui::EndChild();
    time_controller();
}

pxr::GfFrustum UsdviewEngine::live_camera_frustum(pxr::UsdTimeCode time)
{
    // Lens resolves from the LOCKED scene camera when locked (you are
    // looking through it), else from the rig's own lens; the transform
    // always comes from the rig's live navigation pose — the viewport
    // keeps steering freely, scene cameras keep their keyed animation, and
    // the two only meet through the camera lock.
    const pxr::GfCamera* lens_override = nullptr;
    pxr::GfCamera locked_lens;
    if (rig_ && rig_->locked()) {
        auto prim =
            pxr::UsdGeomCamera::Get(stage_->get_usd_stage(), rig_->locked_to());
        if (prim) {
            locked_lens = prim.GetCamera(time);
            lens_override = &locked_lens;
        }
    }

    double aspect =
        double(render_buffer_size_[0]) / double(render_buffer_size_[1]);
    if (!(aspect > 0.0) || !std::isfinite(aspect)) {
        aspect = 1.0;
    }
    return rig_->view_frustum(lens_override, aspect);
}

void UsdviewEngine::time_controller()
{
    // The slider displays TIME CODES directly (labeled seconds — the
    // editor's tc-as-seconds convention; frames = tc * tps exist only as
    // the dope sheet's display layer) over the SAME range Stage::tick
    // advances through. Playback advance lives in Stage::tick (one time
    // code per wall-clock second, real elapsed dt, headless parity); this
    // UI only scrubs and toggles.
    auto range_tc = stage_->playback_time_code_range();
    float range_min = static_cast<float>(range_tc.first);
    float range_max = static_cast<float>(range_tc.second);

    timecode = stage_->get_render_time().GetValue();

    if (is_active && ImGui::IsKeyReleased(ImGuiKey_Space)) {
        stage_->set_playing(!stage_->is_playing());
    }
    if (stage_->is_playing()) {
        // Show the tick-driven playhead while playing (slider is read-only
        // then; scrubbing pauses first).
        ImGui::ProgressBar(
            (timecode - range_min) / std::max(1e-6f, (range_max - range_min)),
            ImVec2(ImGui::GetContentRegionAvail().x, 0.0f));
    }
    else {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        if (ImGui::SliderFloat(
                "##timecode", &timecode, range_min, range_max, "%.2f s")) {
            stage_->set_render_time(timecode);
        }
    }
}

bool UsdviewEngine::JoystickButtonUpdate(int button, bool pressed)
{
    rig_->camera()->JoystickButtonUpdate(button, pressed);
    return false;
}

bool UsdviewEngine::JoystickAxisUpdate(int axis, float value)
{
    rig_->camera()->JoystickUpdate(axis, value);
    return false;
}

bool UsdviewEngine::KeyboardUpdate(int key, int scancode, int action, int mods)
{
    // 'B' key toggles brush mode
    if (key == camera_keys::B && action == camera_keys::kPress) {
        brush_mode_ = !brush_mode_;
        is_drawing_ = false;
        brush_new_point_ = false;
        spdlog::info("Brush mode: {}", brush_mode_ ? "ON" : "OFF");
        return true;
    }

    if (is_active) {
        rig_->camera()->KeyboardUpdate(key, scancode, action, mods);
    }
    return false;
}

bool UsdviewEngine::MousePosUpdate(double xpos, double ypos)
{
    rig_->camera()->MousePosUpdate(xpos, ypos);

    // Brush mode: sample the brush position during a drag (pen down). We do
    // NOT gate on is_hovered here — ImGui::IsItemHovered() returns false
    // while the mouse button is held down (ImGui treats it as active/drag,
    // not hover), so requiring hover would suppress every point after the
    // initial mouse-down point. is_drawing_ (set on left-press, cleared on
    // left-release) is the correct pen-down guard.
    if (brush_mode_ && is_drawing_) {
        auto mouse_pos_rel = ImGui::GetMousePos() - cached_viewport_pos_;
        glm::vec3 world_pos = pick_world_pos(mouse_pos_rel.x, mouse_pos_rel.y);

        // Only signal new point if it moved enough
        float dist = glm::length(
            glm::vec2(
                world_pos.x - brush_point_.x, world_pos.y - brush_point_.y));
        if (dist > 0.001f) {
            brush_point_ = world_pos;
            brush_time_ =
                static_cast<float>(ImGui::GetTime() - stroke_start_time_);
            brush_active_ = true;
            brush_new_point_ = true;
            emit_brush_state();
        }
    }

    return false;
}

bool UsdviewEngine::MouseScrollUpdate(double xoffset, double yoffset)
{
    if (is_hovered) {
        rig_->camera()->MouseScrollUpdate(xoffset, yoffset);
    }
    return false;
}

bool UsdviewEngine::MouseButtonUpdate(int button, int action, int mods)
{
    // Middle button: camera control (orbit or pan based on Shift)
    // PRESS only inside widget, RELEASE anywhere to prevent stuck state
    if (button == camera_keys::kMouseMiddle) {
        if (action == camera_keys::kPress && is_hovered) {
            rig_->camera()->MouseButtonUpdate(button, action, mods);
        }
        else if (action == camera_keys::kRelease) {
            rig_->camera()->MouseButtonUpdate(button, action, mods);
        }
        return false;
    }

    ImGuiIO& io = ImGui::GetIO();

    // If ImGui wants the mouse (including ImGuizmo), don't process picking
    if (io.WantCaptureMouse)
        return false;

    bool shift_pressed = io.KeyShift;

    // Brush mode: left click starts/stops stroke
    if (brush_mode_) {
        if (button == camera_keys::kMouseLeft &&
            action == camera_keys::kPress && is_hovered) {
            is_drawing_ = true;
            stroke_start_time_ = ImGui::GetTime();

            // First point
            auto mouse_pos_rel = ImGui::GetMousePos() - cached_viewport_pos_;
            brush_point_ = pick_world_pos(mouse_pos_rel.x, mouse_pos_rel.y);
            brush_time_ = 0.0f;
            brush_active_ = true;
            brush_new_point_ = true;
            emit_brush_state();
            return false;
        }
        if (button == camera_keys::kMouseLeft &&
            action == camera_keys::kRelease) {
            if (is_drawing_) {
                spdlog::info("Brush pen up at time={:.3f}", brush_time_);
                brush_active_ = false;
                brush_new_point_ = true;  // signal pen-up
                emit_brush_state();
            }
            is_drawing_ = false;
            return false;
        }
        return false;
    }

    // Normal mode: left button picking/selection only
    if (button == camera_keys::kMouseLeft && action == camera_keys::kPress &&
        is_hovered) {
        // Trigger picking
        left_mouse_pressed = true;
        return false;
    }
    if (button == camera_keys::kMouseLeft && action == camera_keys::kRelease) {
        left_mouse_pressed = false;
        return false;
    }

    // Right button: clear selection
    if (button == camera_keys::kMouseRight && action == camera_keys::kPress &&
        is_hovered) {
        // Clear selection
        on_prim_selected(pxr::SdfPath());  // Empty path clears selection
        if (window) {
            window->events().emit_any("viewport_prim_picked", pxr::SdfPath());
        }
        return false;
    }

    return false;
}

void UsdviewEngine::Animate(float elapsed_time_seconds)
{
    // Camera rig animation (input integration + scene-driven follow), the
    // camera lock sync, view-frame publishing and playback advance all run
    // in Stage::tick — the widget only forwards raw input (between ticks,
    // through the rig camera's Keyboard*/Mouse* methods) and renders the
    // live pose. A FREE camera therefore never follows animation here:
    // only the lock makes the view follow a (keyed) scene camera.

    IWidget::Animate(elapsed_time_seconds);
}

void UsdviewEngine::CreateGLContext()
{
    // Delegate to the canonical RHI helper. HgiGL reads glGetString(GL_VERSION)
    // when UsdImagingGLEngine is constructed (called right after this in the
    // ctor), so a hardware-accelerated 4.5 context must be current first.
    // The old GetConsoleWindow()+wglCreateContext path had no 4.5 upgrade and
    // only worked incidentally because Ruzino.exe had already brought up a GLFW
    // window; this is the robust, shared implementation.
    if (!RHI::ensure_gl_driver_loaded()) {
        spdlog::error(
            "UsdviewEngine::CreateGLContext: failed to create OpenGL 4.5 "
            "context");
    }
}

UsdviewEngine::~UsdviewEngine()
{
    // Rig state (Stage-owned) persists through SavePose on interaction
    // ticks; nothing to flush here — the rig outlives the viewport.
    command_list_ = nullptr;
    data_.reset();
    assert(RHI::get_device());
    renderer_.reset();
    hgi.reset();
}

bool UsdviewEngine::BuildUI()
{
    // Initialize ImGuizmo for this frame
    ImGuizmo::BeginFrame();

    // Subscribe to selection events on first frame
    subscribe_to_selection_events();

    auto delta_time = ImGui::GetIO().DeltaTime;

    if (size_changed) {
        auto size = ImGui::GetContentRegionAvail();
        if (size.y > 26)
            size.y -= 26;
        RenderBackBufferResized(size.x, size.y);
    }

    if (render_buffer_size_[0] > 0 && render_buffer_size_[1] > 0) {
        OnFrame(delta_time);
    }

    return true;
}

void UsdviewEngine::SetEditMode(bool editing)
{
    is_editing_ = editing;
}

const void* UsdviewEngine::emit_create_renderer_ui_control()
{
    auto temp = renderer_ui_control;
    renderer_ui_control = nullptr;
    return temp;
}

pxr::VtValue UsdviewEngine::get_renderer_setting(const pxr::TfToken& id) const
{
    return renderer_->GetRendererSetting(id);
}

void UsdviewEngine::set_renderer_setting(
    const pxr::TfToken& id,
    const pxr::VtValue& value)
{
    settings[id] = value;
    renderer_->SetRendererSetting(id, value);
}

void UsdviewEngine::finish_render()
{
    if (!renderer_) {
        return;
    }

    renderer_->StopRenderer();
    auto hacked_handle =
        renderer_->GetRendererSetting(pxr::TfToken("VulkanColorAov"));

    if (hacked_handle.IsHolding<const void*>()) {
        // The plugin returns the ITexture* itself (single pointer), matching
        // get_output_texture's convention — NOT a pointer to a TextureHandle.
        auto rendered =
            const_cast<nvrhi::ITexture*>(static_cast<const nvrhi::ITexture*>(
                hacked_handle.Get<const void*>()));
        if (rendered) {
            if (!command_list_) {
                command_list_ = RHI::get_device()->createCommandList();
            }
            RHI::copy_from_texture(
                data_->nvrhi_texture, rendered, command_list_.Get());
        }
        RHI::get_device()->waitForIdle();
        RHI::get_device()->runGarbageCollection();
    }
    else {
        copy_to_presentation();
    }

    // Also retrieve TLAS if needed
    auto tlas_handle =
        renderer_->GetRendererSetting(pxr::TfToken("VulkanTLAS"));
    if (tlas_handle.IsHolding<const void*>()) {
        auto tlas_ptr = tlas_handle.Get<const void*>();
        auto tlas =
            static_cast<nvrhi::rt::IAccelStruct*>(const_cast<void*>(tlas_ptr));
    }
}

ImGuiWindowFlags UsdviewEngine::GetWindowFlag()
{
    return ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoCollapse |
           ImGuiWindowFlags_NoScrollbar;
}

const char* UsdviewEngine::GetWindowName()
{
    return "UsdView Engine";
}

std::string UsdviewEngine::GetWindowUniqueName()
{
    return "Hydra Renderer";
}

void UsdviewEngine::RenderBackBufferResized(float x, float y)
{
    render_buffer_size_[0] = x;
    render_buffer_size_[1] = y;

    renderer_->SetRenderBufferSize(render_buffer_size_);
    renderer_->SetRenderViewport(
        pxr::GfVec4d{ 0.0,
                      0.0,
                      double(render_buffer_size_[0]),
                      double(render_buffer_size_[1]) });

    data_->nvrhi_texture = nullptr;
    data_->staging = nullptr;
    texture_data_.resize(
        render_buffer_size_[0] * render_buffer_size_[1] *
        RHI::calculate_bytes_per_pixel(data_->present_format));
}

void UsdviewEngine::emit_brush_state()
{
    // Broadcast the current brush snapshot to every subscriber. Synchronous,
    // multi-subscriber: all open editors receive the same event regardless of
    // registration order, fixing the destroy-on-read starvation bug.
    if (!window) {
        return;
    }
    ViewportBrushState state{
        brush_point_, brush_time_, brush_active_, brush_new_point_
    };
    window->events().emit_any(ViewportEvents::BRUSH_STATE, std::any(state));
}

void UsdviewEngine::emit_pick_event(const std::shared_ptr<PickEvent>& event)
{
    if (!window) {
        return;
    }
    window->events().emit_any(ViewportEvents::PICK_EVENT, std::any(event));
}

glm::vec3 UsdviewEngine::pick_world_pos(double screen_x, double screen_y)
{
    using namespace pxr;

    if (render_buffer_size_[0] <= 0 || render_buffer_size_[1] <= 0 ||
        !renderer_)
        return screen_to_world(screen_x, screen_y);

    // Normalize to [0, 1] then to NDC
    float ndc_x =
        static_cast<float>((screen_x / render_buffer_size_[0]) * 2.0 - 1.0);
    float ndc_y =
        static_cast<float>(1.0 - (screen_y / render_buffer_size_[1]) * 2.0);

    // Use the cached frustum (aspect-ratio-corrected) — same as picking
    GfFrustum frustum = cached_frustum_;

    auto narrowed = frustum.ComputeNarrowedFrustum(
        { ndc_x, ndc_y },
        { 1.0 / render_buffer_size_[0], 1.0 / render_buffer_size_[1] });

    UsdPrim root = stage_->get_usd_stage()->GetPseudoRoot();
    GfVec3d point, normal;
    SdfPath path, instancer;
    HdInstancerContext ctx;
    int hitInstance;

    if (renderer_->TestIntersection(
            narrowed.ComputeViewMatrix(),
            narrowed.ComputeProjectionMatrix(),
            root,
            _renderParams,
            &point,
            &normal,
            &path,
            &instancer,
            &hitInstance,
            &ctx)) {
        return glm::vec3(
            static_cast<float>(point[0]),
            static_cast<float>(point[1]),
            static_cast<float>(point[2]));
    }

    // No hit — fallback to Z=0 plane
    return screen_to_world(screen_x, screen_y);
}

glm::vec3 UsdviewEngine::screen_to_world(double screen_x, double screen_y)
{
    using namespace pxr;

    if (render_buffer_size_[0] <= 0 || render_buffer_size_[1] <= 0)
        return glm::vec3(0.0f);

    // Screen → NDC
    float ndc_x =
        static_cast<float>((screen_x / render_buffer_size_[0]) * 2.0 - 1.0);
    float ndc_y =
        static_cast<float>(1.0 - (screen_y / render_buffer_size_[1]) * 2.0);

    // Use cached frustum (aspect-ratio-corrected)
    GfFrustum frustum = cached_frustum_;

    GfMatrix4d view = frustum.ComputeViewMatrix();
    GfMatrix4d proj = frustum.ComputeProjectionMatrix();
    GfMatrix4d vp = view * proj;
    GfMatrix4d inv_vp = vp.GetInverse();

    // Unproject near and far points using matrix * homogeneous vector
    GfVec4d near_h = inv_vp * GfVec4d(ndc_x, ndc_y, -1.0, 1.0);
    GfVec4d far_h = inv_vp * GfVec4d(ndc_x, ndc_y, 1.0, 1.0);
    near_h /= near_h[3];
    far_h /= far_h[3];

    // Ray from near to far
    GfVec3d origin(near_h[0], near_h[1], near_h[2]);
    GfVec3d dir(
        far_h[0] - near_h[0], far_h[1] - near_h[1], far_h[2] - near_h[2]);

    // Intersect with Z=0 plane (paper plane)
    if (std::abs(dir[2]) > 1e-8) {
        double t = -origin[2] / dir[2];
        if (t > 0) {
            return glm::vec3(
                static_cast<float>(origin[0] + t * dir[0]),
                static_cast<float>(origin[1] + t * dir[1]),
                0.0f);
        }
    }

    // Fallback: return NDC mapped to [-1, 1] range
    return glm::vec3(ndc_x, ndc_y, 0.0f);
}
void UsdviewEngine::subscribe_to_selection_events()
{
    if (!selection_event_subscribed_ && window) {
        selection_event_subscribed_ = true;
        // The bus never unsubscribes and this panel can be closed and
        // recreated — guard the callback with a weak marker so it no-ops
        // after destruction instead of calling into freed memory.
        std::weak_ptr<bool> alive = lifetime_marker_;
        window->events().subscribe_any(
            "prim_selected", [this, alive](const std::any& event_data) {
                if (alive.expired())
                    return;
                try {
                    const auto& path = std::any_cast<pxr::SdfPath>(event_data);
                    on_prim_selected(path);
                }
                catch (const std::bad_any_cast&) {
                    // Silently ignore invalid event data
                }
            });
    }
}

void UsdviewEngine::on_prim_selected(const pxr::SdfPath& path)
{
    current_selected_path_ = path;

    // Highlight the selected prim in the viewport
    pxr::SdfPathVector selected_paths;
    if (!path.IsEmpty()) {
        selected_paths.push_back(path);
    }
    renderer_->SetSelected(selected_paths);

    //// Show bounding box for selected prim
    // pxr::UsdImagingGLRenderParams::BBoxVector bboxes;
    // if (!path.IsEmpty()) {
    //     auto prim = stage_->get_usd_stage()->GetPrimAtPath(path);
    //     if (prim && prim.IsA<pxr::UsdGeomBoundable>()) {
    //         pxr::UsdGeomBoundable boundable(prim);
    //         pxr::VtArray<pxr::GfVec3f> extent;
    //         if (boundable.GetExtentAttr().Get(&extent) && extent.size() == 2)
    //         {
    //             // Create bounding box from extent
    //             pxr::GfRange3d range(
    //                 pxr::GfVec3d(extent[0][0], extent[0][1], extent[0][2]),
    //                 pxr::GfVec3d(extent[1][0], extent[1][1], extent[1][2]));

    //            // Get world transform
    //            pxr::UsdGeomXformable xformable(prim);
    //            pxr::GfMatrix4d xform;
    //            bool reset;
    //            xformable.GetLocalTransformation(
    //                &xform, &reset, stage_->get_current_time());

    //            bboxes.push_back(pxr::GfBBox3d(range, xform));
    //        }
    //    }
    //}

    //_renderParams.bboxes = bboxes;
    //_renderParams.bboxLineColor =
    //    pxr::GfVec4f(1.0f, 0.7f, 0.0f, 1.0f);  // Orange
    //_renderParams.bboxLineDashSize = 3.0f;
}

void UsdviewEngine::DrawGizmo(
    const ImVec2& viewport_pos,
    const ImVec2& viewport_size)
{
    using namespace pxr;

    // Only show gizmo if there's a selected object
    if (current_selected_path_.IsEmpty())
        return;

    auto prim = stage_->get_usd_stage()->GetPrimAtPath(current_selected_path_);
    if (!prim || !prim.IsA<UsdGeomXformable>())
        return;

    UsdGeomXformable xformable(prim);

    // Get world transform matrix using the RENDER time (not necessarily
    // Default)
    UsdTimeCode current_time = stage_->get_render_time();
    GfMatrix4d object_matrix =
        xformable.ComputeLocalToWorldTransform(current_time);

    // Get camera matrices (live navigation pose, matching the render path)
    GfFrustum frustum = live_camera_frustum(current_time);

    GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();
    GfMatrix4d projectionMatrix = frustum.ComputeProjectionMatrix();

    // Convert to float arrays for ImGuizmo
    float view[16], projection[16], matrix[16];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            view[i * 4 + j] = static_cast<float>(viewMatrix[i][j]);
            projection[i * 4 + j] = static_cast<float>(projectionMatrix[i][j]);
            matrix[i * 4 + j] = static_cast<float>(object_matrix[i][j]);
        }
    }

    // Set ImGuizmo rect to match the viewport
    ImGuizmo::SetRect(
        viewport_pos.x, viewport_pos.y, viewport_size.x, viewport_size.y);
    ImGuizmo::SetDrawlist();
    ImGuizmo::Enable(true);

    // Draw the gizmo
    ImGuizmo::Manipulate(
        view,
        projection,
        gizmo_operation_,
        gizmo_mode_,
        matrix,
        nullptr,
        gizmo_use_snap_ ? gizmo_snap_ : nullptr);

    // If the gizmo was manipulated, update the USD transform
    if (ImGuizmo::IsUsing()) {
        // Convert back to GfMatrix4d
        GfMatrix4d new_world_matrix;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                new_world_matrix[i][j] = matrix[i * 4 + j];
            }
        }

        // Convert world space transform to local space
        GfMatrix4d parent_world_matrix(1.0);
        UsdPrim parent = prim.GetParent();
        if (parent && parent.IsA<UsdGeomXformable>()) {
            UsdGeomXformable parent_xformable(parent);
            parent_world_matrix =
                parent_xformable.ComputeLocalToWorldTransform(current_time);
        }

        GfMatrix4d local_matrix =
            new_world_matrix * parent_world_matrix.GetInverse();

        // Auto-key off: gizmo edits write the static default pose (they do
        // not record onto the timeline). Auto-key on: author/overwrite the
        // sample at the playhead, like Blender's automatic keyframing.
        UsdTimeCode write_time =
            stage_->is_auto_key() ? current_time : UsdTimeCode::Default();

        bool op_set = true;
        if (animation_keys::IsAuthorableStack(xformable)) {
            // Author on the decomposed channels so keyed transforms
            // interpolate via quaternion slerp instead of matrix
            // element-lerp; legacy matrix ops are migrated inside.
            op_set = animation_keys::AuthorLocalTransform(
                xformable, local_matrix, write_time);
        }
        else {
            // Genuinely exotic stack the editor cannot decompose: fall back
            // to the collapse strategy.
            xformable.ClearXformOpOrder();
            UsdGeomXformOp transformOp = xformable.MakeMatrixXform();
            transformOp.Set(local_matrix, write_time);
        }

        if (op_set) {
            // Editors (dope sheet) poll the animation revision instead of
            // window events.
            stage_->notify_animation_keys_changed();
        }
    }
}

void UsdviewEngine::DrawCameraLockOverlay(
    const ImVec2& viewport_pos,
    const ImVec2& viewport_size)
{
    // Blender-style padlock on the render frame: one click toggles the
    // camera lock. Locked = navigation authors the scene camera (auto-key
    // records at the playhead) and its keyed animation drives the view;
    // unlocked = free camera that never touches scene cameras. Top-LEFT
    // corner — the top-right hosts the axis gizmo.
    if (!rig_ || !stage_)
        return;

    pxr::SdfPath lock_target = stage_->get_main_camera();
    if (lock_target.IsEmpty()) {
        auto cameras = stage_->get_scene_cameras();
        if (!cameras.empty())
            lock_target = cameras.front();
    }

    const bool locked = rig_->locked();
    const bool can_lock = locked || !lock_target.IsEmpty();

    const float pad = 10.0f;
    const float size = 26.0f;
    ImGui::SetCursorScreenPos(
        ImVec2(viewport_pos.x + pad, viewport_pos.y + pad));
    ImGui::PushID("camera_lock");
    if (!can_lock)
        ImGui::BeginDisabled();
    if (ImGui::InvisibleButton("padlock", ImVec2(size, size))) {
        if (locked)
            rig_->unlock();
        else
            rig_->lock_to(lock_target);
    }
    if (!can_lock)
        ImGui::EndDisabled();

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        if (locked) {
            ImGui::SetTooltip(
                "Camera locked to %s:\n"
                "navigation drives the camera,\n"
                "its keyed animation drives the view.\n"
                "Click to unlock.",
                rig_->locked_to().GetName().c_str());
        }
        else if (can_lock) {
            ImGui::SetTooltip(
                "Lock camera to view (%s):\n"
                "navigation drives the camera instead of the free view.\n"
                "Click to lock.",
                lock_target.GetName().c_str());
        }
        else {
            ImGui::SetTooltip(
                "No scene camera to lock to.\n"
                "Camera menu -> Create Camera From View adds one.");
        }
    }

    // Hand-drawn padlock (the build carries no icon font): a backing chip
    // carries the state color; the glyph is body + shackle + keyhole drawn
    // with the window drawlist.
    const bool hovered = can_lock && ImGui::IsItemHovered();
    const ImVec2 rmin = ImGui::GetItemRectMin();
    const ImVec2 rmax = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImU32 chip =
        locked ? IM_COL32(71, 114, 179, 230) : IM_COL32(28, 28, 30, 150);
    if (hovered)
        chip = locked ? IM_COL32(96, 146, 214, 255)
                      : IM_COL32(58, 58, 62, 220);
    dl->AddRectFilled(rmin, rmax, chip, 6.0f);
    dl->AddRect(
        rmin, rmax, IM_COL32(255, 255, 255, locked ? 100 : 45), 6.0f);

    const ImVec2 c((rmin.x + rmax.x) * 0.5f, (rmin.y + rmax.y) * 0.5f);
    const float body_w = size * 0.42f;
    const float body_h = size * 0.32f;
    const float shackle_r = body_w * 0.52f;
    const float stroke = size * 0.10f;
    constexpr float kPi = 3.14159265f;
    const ImU32 glyph = can_lock ? IM_COL32(238, 240, 244, 255)
                                 : IM_COL32(160, 160, 160, 150);

    // Body sits slightly below center, leaving headroom for the shackle.
    const ImVec2 body_min(c.x - body_w * 0.5f, c.y + size * 0.02f);
    const ImVec2 body_max(c.x + body_w * 0.5f, body_min.y + body_h);
    dl->AddRectFilled(body_min, body_max, glyph, 2.5f);
    if (locked) {
        dl->AddCircleFilled(
            ImVec2((body_min.x + body_max.x) * 0.5f,
                   (body_min.y + body_max.y) * 0.56f),
            body_w * 0.08f,
            chip,
            10);
    }

    // Shackle: closed = half-ring seated on the body; open = the same
    // half-ring lifted and slid right, detached from the body.
    const float lift = locked ? 0.0f : shackle_r * 0.55f;
    const float slide = locked ? 0.0f : shackle_r * 0.60f;
    dl->PathArcTo(
        ImVec2(c.x + slide, body_min.y - lift),
        shackle_r,
        kPi,
        2.0f * kPi,
        20);
    dl->PathStroke(glyph, 0, stroke);

    // Locked camera name beside the padlock (with a 1px shadow for
    // readability over bright renders).
    if (locked) {
        const char* name = rig_->locked_to().GetName().c_str();
        const ImVec2 text_pos(rmax.x + 8.0f, rmin.y);
        dl->AddText(
            ImVec2(text_pos.x + 1.0f, text_pos.y + 1.0f),
            IM_COL32(0, 0, 0, 160),
            name);
        dl->AddText(text_pos, IM_COL32(230, 235, 245, 220), name);
    }

    ImGui::PopID();
}

void UsdviewEngine::DrawViewManipulate(
    const ImVec2& viewport_pos,
    const ImVec2& viewport_size)
{
    using namespace pxr;

    // The corner axis gizmo mirrors what the viewport renders: the LIVE
    // rig pose (never the USD-side camera value — once a camera carries
    // keys, Default-time queries are shadowed and the gizmo would freeze
    // at the last keyed sample while the view keeps moving). Locked to a
    // scene camera the rig pose IS the camera pose, so the gizmo follows
    // the camera's animation naturally.
    UsdTimeCode current_time = stage_->get_render_time();
    GfFrustum frustum = live_camera_frustum(current_time);
    GfMatrix4d viewMatrix = frustum.ComputeViewMatrix();

    // Place the view manipulator in top-right corner of viewport
    float view_manipulate_right = viewport_pos.x + viewport_size.x;
    float view_manipulate_top = viewport_pos.y;

    // Calculate camera distance for ViewManipulate
    GfVec3d cam_pos = rig_->camera()->GetPosition();
    GfVec3d target_pos(0, 0, 0);
    if (auto* third_camera = rig_->third_person()) {
        target_pos = third_camera->GetTargetPosition();
    }
    else {
        // For first person, use a point in front of the camera
        target_pos = cam_pos + rig_->camera()->GetDir() * 10.0;
    }
    float distance = static_cast<float>((target_pos - cam_pos).GetLength());

    // Setup ImGuizmo environment for this draw call
    ImGuizmo::SetRect(
        viewport_pos.x, viewport_pos.y, viewport_size.x, viewport_size.y);
    ImGuizmo::SetDrawlist();

    if (draw_z_up_view_cube(
            viewMatrix,
            distance,
            ImVec2(
                view_manipulate_right - view_manipulate_size_ - 10,
                view_manipulate_top + 10),
            ImVec2(view_manipulate_size_, view_manipulate_size_))) {
        // Extract camera orientation from view matrix
        // View matrix transforms from world to camera space
        GfMatrix4d camera_matrix = viewMatrix.GetInverse();

        // Extract position and direction from camera matrix
        GfVec3d new_cam_pos(
            camera_matrix[3][0], camera_matrix[3][1], camera_matrix[3][2]);
        GfVec3d new_cam_dir(
            -camera_matrix[2][0], -camera_matrix[2][1], -camera_matrix[2][2]);
        GfVec3d new_cam_up(
            camera_matrix[1][0], camera_matrix[1][1], camera_matrix[1][2]);

        new_cam_dir.Normalize();
        new_cam_up.Normalize();

        // Update the rig (SetCameraStateFromMatrix/LookTo also persist the
        // pose and mark it user-driven for the camera-lock arbitration).
        if (auto* third_camera = rig_->third_person()) {
            third_camera->SetCameraStateFromMatrix(
                new_cam_pos, new_cam_dir, new_cam_up);
        }
        else if (auto* first_camera = rig_->first_person()) {
            first_camera->LookTo(new_cam_pos, new_cam_dir, new_cam_up);
            first_camera->SavePose();
            first_camera->MarkInteraction();
        }
    }
}

RUZINO_NAMESPACE_CLOSE_SCOPE
