#pragma once
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdLux/sphereLight.h>

#include <unordered_set>
#include <vector>

#include "camera/camera_lock.hpp"
#include "camera/camera_rig.hpp"
#include "character/character_controller.h"
#include "events/event_bus.h"
#include "input/input_state.h"
#include "pxr/usd/usdGeom/cube.h"
#include "pxr/usd/usdGeom/cylinder.h"
#include "pxr/usd/usdGeom/mesh.h"
#include "pxr/usd/usdGeom/sphere.h"
#include "pxr/usd/usdGeom/xform.h"
#include "pxr/usd/usdLux/diskLight.h"
#include "pxr/usd/usdLux/distantLight.h"
#include "pxr/usd/usdLux/domeLight.h"
#include "pxr/usd/usdLux/rectLight.h"
#include "pxr/usd/usdShade/material.h"
#include "stage/api.h"
#include "stage/ecs_systems.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

struct GraphCookStatus;

class STAGE_API Stage {
   public:
    Stage();
    ~Stage();
    // Add a new initializer for custom stage file
    Stage(const std::string& stage_path);

    bool should_simulate() const
    {
        return render_time_code >= current_time_code;
    }

    void tick(float ellapsed_time);
    void finish_tick();

    pxr::UsdTimeCode get_current_time();
    void set_current_time(pxr::UsdTimeCode time);

    pxr::UsdTimeCode get_render_time();
    void set_render_time(pxr::UsdTimeCode time);

    pxr::UsdPrim add_prim(const pxr::SdfPath& path);
    pxr::UsdShadeMaterial create_material(const pxr::SdfPath& path);

    pxr::UsdGeomSphere create_sphere(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath());
    pxr::UsdGeomCylinder create_cylinder(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath());
    pxr::UsdGeomCube create_cube(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath());
    pxr::UsdGeomXform create_xform(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath());
    pxr::UsdGeomMesh create_mesh(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath());

    pxr::UsdLuxRectLight create_rect_light(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath()) const;

    pxr::UsdLuxDistantLight create_distant_light(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath()) const;

    pxr::UsdLuxDiskLight create_disk_light(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath()) const;

    pxr::UsdLuxDomeLight create_dome_light(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath()) const;

    // Hosek-Wilkie sky rig (the editor's atmosphere entry): a
    // HosekWilkieSky dome — RuzinoSky codeless schema, no generated C++
    // class — carrying an authored inputs:sunDirection, plus a "Sun"
    // DistantLight child whose direction the tick loop keeps synced to it
    // (stage/hosek_sky.cpp). turbidity / groundAlbedo / shader_path come
    // from the schema fallbacks until edited.
    pxr::UsdPrim create_sky_rig(
        const pxr::SdfPath& path = pxr::SdfPath::EmptyPath()) const;

    pxr::UsdLuxSphereLight create_sphere_light(const pxr::SdfPath& path) const
    {
        return create_prim<pxr::UsdLuxSphereLight>(path, "sphere_light");
    }

    void remove_prim(const pxr::SdfPath& path);

    [[nodiscard]] std::string stage_content() const;

    [[nodiscard]] pxr::UsdStageRefPtr get_usd_stage() const;

    void save_string_to_usd(const pxr::SdfPath& path, const std::string& data);
    std::string load_string_from_usd(const pxr::SdfPath& path);
    void import_usd_as_payload(
        const std::string& path_string,
        const pxr::SdfPath& sdf_path);

    void import_usd_as_reference(
        const std::string& path_string,
        const pxr::SdfPath& sdf_path);

    void import_materialx(
        const std::string& path_string,
        const pxr::SdfPath& sdf_path);
    const std::string& GetStagePath()
    {
        return m_stage_path;
    }

    // File operations
    void Save();
    void SaveAs(const std::string& new_path);
    bool OpenStage(const std::string& path);

    // Session persistence: which editors were open
    void save_open_editors(const std::vector<std::string>& entries);
    std::vector<std::string> load_open_editors();

    // ========================================================================
    // Modifier Layer (Persistent Sidecar File)
    // ========================================================================
    pxr::SdfLayerHandle get_modifier_layer();
    std::string get_modifier_layer_path() const;
    void save_modifier_layer();
    void load_modifier_layer();

    // ========================================================================
    // ECS Interface
    // ========================================================================

    // Get ECS registry
    entt::registry& get_registry()
    {
        return registry_;
    }
    const entt::registry& get_registry() const
    {
        return registry_;
    }

    // Get USD prim from entity
    pxr::UsdPrim get_prim_from_entity(entt::entity entity);

    // Find entity by SdfPath
    entt::entity find_entity_by_path(const pxr::SdfPath& path);

    // Sync all entities to USD
    void sync_entities_to_usd();

    // Load all prims from USD to ECS
    void load_prims_to_ecs();

    // Traverse stage and return prim information for debugging
    std::string traverse_stage(int max_depth = -1) const;

    // Get systems
    ecs::AnimationSystem* get_animation_system()
    {
        return animation_system_.get();
    }
    ecs::UsdSyncSystem* get_usd_sync_system()
    {
        return usd_sync_system_.get();
    }
    ecs::PhysicsSystem* get_physics_system()
    {
        return physics_system_.get();
    }

    // Get stage listener
    class StageListener* get_stage_listener()
    {
        return stage_listener_.get();
    }

    // Stage-scoped broadcast bus (module-independent events/event_bus.h).
    // The HosekWilkieSky sun-rig linkage publishes/ subcribes here; GUI
    // code can hook the same bus without touching the window's bus.
    EventBus& events()
    {
        return events_;
    }

    // ========================================================================
    // Gameplay (character controllers)
    // ========================================================================

    // Process-wide input snapshot owned by the stage. The window layer
    // publishes raw key/mouse events into it; the character system and the
    // viewport (view-frame reference) consume it.
    input::InputState& get_input_state() const
    {
        return *input_state_;
    }

    character::CharacterControllerSystem* get_character_system()
    {
        return character_system_.get();
    }

    // ========================================================================
    // Camera rig / scene cameras / timeline
    // ========================================================================

    // The view (free-navigation) camera rig. Stage-owned so the pose
    // survives viewport close/reopen; persists on the hidden
    // /metadata/ViewCamera prim. Locked to a scene camera it becomes
    // Blender's camera-to-view binding (bidirectional sync in tick, see
    // camera/camera_lock.hpp).
    camera::CameraRig& get_camera_rig() const
    {
        return *camera_rig_;
    }

    // Scene cameras = visible UsdGeomCamera prims (ecs::CameraComponent,
    // notice-driven discovery). Main camera first (`camera:main` marker
    // attr), then stable path order.
    std::vector<pxr::SdfPath> get_scene_cameras() const;
    pxr::SdfPath get_main_camera() const;
    void set_main_camera(const pxr::SdfPath& path);

    // Create a UsdGeomCamera at the current view pose (root layer, static
    // default), mark it main and LOCK the rig to it — the entry point for
    // camera animation. Creating a camera is optional: without one the rig
    // simply stays free and nothing in the scene is touched.
    pxr::SdfPath create_camera_from_view();

    // Timeline: playback advance runs in tick() with the real elapsed dt
    // (the GUI only toggles/scrubs — the old per-UI-frame advance was
    // frame-rate coupled). auto-key gates whether edits author time
    // samples at the playhead (Blender's record dot).
    bool is_playing() const
    {
        return playing_;
    }
    void set_playing(bool playing)
    {
        playing_ = playing;
    }
    bool is_auto_key() const
    {
        return auto_key_;
    }
    void set_auto_key(bool auto_key)
    {
        auto_key_ = auto_key;
    }

    // The playback range in TIME CODES: the stage's authored
    // startTimeCode/endTimeCode, else the 0..10 default. Single source of
    // truth for the tick advance AND the UI slider (which displays time
    // codes directly, labeled seconds — the editor's tc-as-seconds
    // convention).
    std::pair<double, double> playback_time_code_range() const;

    // Monotonic counter bumped on every keyframe write (the animation_keys
    // helpers and the camera lock call notify_...). Editors poll it to
    // rebuild rows, so lock-driven auto-keying shows up in the dope sheet.
    uint64_t animation_revision() const
    {
        return animation_revision_;
    }
    void notify_animation_keys_changed()
    {
        ++animation_revision_;
    }

    uint64_t graph_cook_count(const std::string& path) const;
    std::string graph_cook_error(const std::string& path) const;
    // Null for ordinary graphs. Static graphs are evaluated only by tick().
    std::shared_ptr<const GraphCookStatus> graph_cook_status(
        const pxr::SdfPath& path) const;
    bool request_graph_cook(const pxr::SdfPath& path);
    // Explicit snapshot into the current edit target. Runtime ports never
    // author USD opinions as a side effect of evaluation.
    bool export_graph_output(
        const pxr::SdfPath& path,
        const std::string& port,
        const std::string& attribute);

    bool save_on_destruct = true;

   private:
    // Get prim time info (legacy animation system, internal use)
    bool get_prim_time_info(
        const pxr::SdfPath& path,
        pxr::UsdTimeCode& current_time,
        pxr::UsdTimeCode& render_time) const;

    // Set prim render time (legacy animation system, internal use)
    void set_prim_render_time(const pxr::SdfPath& path, pxr::UsdTimeCode time);

    std::string m_stage_path;
    pxr::UsdStageRefPtr stage;
    pxr::UsdTimeCode current_time_code = pxr::UsdTimeCode(0.0f);
    pxr::UsdTimeCode render_time_code = pxr::UsdTimeCode(0.0f);
    template<typename T>
    T create_prim(const pxr::SdfPath& path, const std::string& baseName) const;

    // ========================================================================
    // ECS Members
    // ========================================================================

    // ECS registry
    entt::registry registry_;

    // Entity -> SdfPath mapping
    std::unordered_map<entt::entity, pxr::SdfPath> entity_to_path_;

    // SdfPath -> Entity mapping
    std::unordered_map<pxr::SdfPath, entt::entity, pxr::SdfPath::Hash>
        path_to_entity_;

    // ECS Systems
    std::unique_ptr<ecs::AnimationSystem> animation_system_;
    std::unique_ptr<ecs::UsdSyncSystem> usd_sync_system_;
    std::unique_ptr<ecs::PhysicsSystem> physics_system_;
    std::unique_ptr<ecs::SceneQuerySystem> scene_query_system_;

    // Gameplay systems
    std::unique_ptr<character::CharacterControllerSystem> character_system_;
    std::shared_ptr<input::InputState> input_state_;

    // Camera rig (view camera) + timeline state. The lock sync itself is a
    // static call (camera::CameraLockSystem::update) in tick().
    std::unique_ptr<camera::CameraRig> camera_rig_;
    bool playing_ = false;
    bool auto_key_ = false;
    uint64_t animation_revision_ = 0;

    // Stage listener
    std::unique_ptr<class StageListener> stage_listener_;

    // Stage-scoped event bus + one-time subscription guard for the
    // HosekWilkieSky sun-rig linkage (rebuilt listeners must not stack
    // duplicate subscribers across OpenStage calls). Sky edits queue into
    // pending_sun_syncs_ during notice dispatch; Stage::tick applies them.
    EventBus events_;
    bool sun_link_subscribed_ = false;
    std::vector<pxr::SdfPath> pending_sun_syncs_;

    // Discovered HosekWilkieSky rigs (seeded at open, kept current by the
    // prim-changed notice). tick() re-syncs each rig's child light at the
    // render time when that time moves, so a KEYED sunDirection drives the
    // sun through playback — the dome itself already evaluates time samples
    // through Hydra; the child DistantLight does not, hence this follow.
    // Unkeyed rigs early out inside sync_sun_light without authoring.
    std::unordered_set<pxr::SdfPath, pxr::SdfPath::Hash> sky_rigs_;
    pxr::UsdTimeCode last_sky_sync_time_;
    bool last_sky_sync_time_valid_ = false;
    void seed_sky_rigs();

    // Persistent modifier layer (sidecar file)
    pxr::SdfLayerHandle modifier_layer_;

    // Prevent circular loop: sync writes to USD -> notice -> on_prim_changed ->
    // mark dirty -> next sync writes again
    bool is_syncing_to_usd_ = false;

    // Create entity from USD prim (internal use)
    entt::entity create_entity_from_prim(const pxr::UsdPrim& prim);

    // ECS callbacks - called by StageListener
    void on_prim_added(const pxr::UsdPrim& prim);
    void on_prim_removed(const pxr::SdfPath& path);
    void on_prim_changed(const pxr::SdfPath& path);

    // ECS discovery: attach driver components to marked prims. Seeding runs
    // once per stage open (prims that predate the listener); notices keep it
    // current afterwards. `Animatable` prims get DynamicLogicComponent,
    // `character:controller` prims get CharacterControllerComponent — both on
    // the shared entity<->path mapping.
    void seed_dynamic_logic_entities();
    void attach_dynamic_logic(const pxr::UsdPrim& prim);
    void attach_character(const pxr::UsdPrim& prim);

    // Scene-camera discovery: attach/refresh ecs::CameraComponent on
    // visible UsdGeomCamera prims (remove it when a prim goes hidden).
    void attach_camera(const pxr::UsdPrim& prim);

    // Publish the rig's ground-projected view frame into the input state
    // so character movement is camera-relative.
    void publish_view_frame();

    // Timeline playback advance (tick): render time moves by dt inside the
    // authored (or default 0..10) range — one time code per wall-clock
    // second, the editor's tc-as-seconds convention.
    void advance_playback(float dt);

    // (Re)create the StageListener for the current UsdStage. Notices only
    // fire for the stage instance the listener was constructed with, so
    // OpenStage must re-arm it after swapping the stage.
    void install_stage_listener();

    // Broadcast HosekWilkieSky edits on events_ (sun-rig linkage trigger)
    void hosek_sky_maybe_emit(const pxr::SdfPath& path);

    // Initialize ECS and StageListener
    void initialize_ecs_systems();
};

STAGE_API std::unique_ptr<Stage> create_global_stage(
    const std::string& usd_name = "../../Assets/stage.usdc");
STAGE_API std::unique_ptr<Stage> create_custom_global_stage(
    const std::string& filename);
RUZINO_NAMESPACE_CLOSE_SCOPE
