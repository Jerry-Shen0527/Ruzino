#include "stage/stage.hpp"
#include "RHI/interaction_trace.hpp"

#include <pxr/base/gf/rotation.h>
#include <pxr/pxr.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/payloads.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/cylinder.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdMtlx/reader.h>
#include <pxr/usd/usdMtlx/utils.h>
#include <pxr/usd/usdShade/material.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <sstream>

#include "GCore/GOP.h"
#include "MaterialXFormat/File.h"
#include "MaterialXFormat/Util.h"
#include "camera/xform_keyframing.h"
#include "stage/animation.h"
#include "stage/hosek_sky.h"
#include "stage_listener/stage_listener.h"

RUZINO_NAMESPACE_OPEN_SCOPE
#define SAVE_ALL_THE_TIME 0

Stage::Stage()
{
    std::string stage_path = "../../Assets/demo_stroke.usdc";
    stage_path = "../../Assets/stage.usdc";

    std::filesystem::path executable_path;

#ifdef _WIN32
    char p[MAX_PATH];
    GetModuleFileNameA(NULL, p, MAX_PATH);
    executable_path = std::filesystem::path(p).parent_path();
#else
    char p[PATH_MAX];
    ssize_t count = readlink("/proc/self/exe", p, PATH_MAX);
    if (count != -1) {
        p[count] = '\0';
        executable_path = std::filesystem::path(p).parent_path();
    }
    else {
        throw std::runtime_error("Failed to get executable path.");
    }
#endif

    std::filesystem::path abs_path;
    if (!stage_path.empty()) {
        abs_path = std::filesystem::path(stage_path);
    }
    else {
        spdlog::error("Path is empty.");
        return;
    }
    if (!abs_path.is_absolute()) {
        abs_path = executable_path / abs_path;
    }
    abs_path = abs_path.lexically_normal();
    m_stage_path = abs_path.string();

    // if stage.usda exists, load it
    stage = pxr::UsdStage::Open(abs_path.string());
    if (stage) {
        initialize_ecs_systems();
        return;
    }

    stage = pxr::UsdStage::CreateNew(abs_path.string());
    stage->SetMetadata(pxr::UsdGeomTokens->metersPerUnit, 1.0);
    stage->SetMetadata(pxr::UsdGeomTokens->upAxis, pxr::TfToken("Z"));

    initialize_ecs_systems();
}

Stage::Stage(const std::string& stage_path)
{
    std::filesystem::path abs_path;
    if (!stage_path.empty()) {
        abs_path = std::filesystem::path(stage_path);
    }
    else {
        spdlog::error("Path is empty.");
        return;
    }
    abs_path = abs_path.lexically_normal();
    m_stage_path = abs_path.string();
    if (std::filesystem::exists(abs_path)) {
        stage = pxr::UsdStage::Open(abs_path.string());
    }
    if (stage) {
        initialize_ecs_systems();
        load_modifier_layer();
        return;
    }
    stage = pxr::UsdStage::CreateNew(abs_path.string());
    stage->SetMetadata(pxr::UsdGeomTokens->metersPerUnit, 1.0);
    stage->SetMetadata(pxr::UsdGeomTokens->upAxis, pxr::TfToken("Z"));

    initialize_ecs_systems();
}

Stage::~Stage()
{
    remove_prim(pxr::SdfPath("/scratch_buffer"));
    if (camera_rig_ && stage) {
        camera_rig_->SaveToStage();
    }
    if (stage && !m_stage_path.empty() && save_on_destruct) {
        stage->GetRootLayer()->Save();
        save_modifier_layer();
    }
}

void Stage::tick(float ellapsed_time)
{
    ui_trace::Scope tick_time("stage.tick");
    // NOTE: ecs::AnimationSystem is intentionally not ticked here — its
    // AnimationComponent was never populated in production. The live
    // per-prim driver is DynamicLogicComponent (view loop below);
    // AnimationSystem stays available for tests.

    // Timeline playback: advance the render time with the REAL elapsed dt
    // (the old GUI-side advance added 1/60 per UI frame, coupling playback
    // speed to the UI frame rate). Scrubbing and play/pause still come
    // from the widgets through set_render_time / set_playing.
    if (playing_) {
        advance_playback(ellapsed_time);
    }

    // HosekWilkieSky sun-rig sync. Two triggers share one pass: edits
    // (queued into pending_sun_syncs_ DEFERRED out of the UsdNotice
    // dispatch, because mutating the stage inside its own change
    // notification aborts USD) and the render time moving (playback or
    // scrubbing), which re-syncs so a KEYED sunDirection drives the child
    // light at the evaluated time — the same "view follows animation"
    // contract as the camera lock. Static rigs early out inside
    // sync_sun_light without authoring anything.
    bool sky_time_moved = !last_sky_sync_time_valid_ ||
                          render_time_code != last_sky_sync_time_;
    if (!pending_sun_syncs_.empty() ||
        (sky_time_moved && !sky_rigs_.empty())) {
        RZ_UI_EVENT("sky.tick", "pending={} time_moved={} time={} rigs={}",
                    pending_sun_syncs_.size(), sky_time_moved,
                    render_time_code.GetValue(), sky_rigs_.size());
        last_sky_sync_time_ = render_time_code;
        last_sky_sync_time_valid_ = true;
        // maybe_emit inserts into sky_rigs_ on every sky edit, so the
        // discovered set is a superset of the pending queue.
        for (const pxr::SdfPath& sky_path : sky_rigs_) {
            std::string err;
            ui_trace::Scope sun_sync("sky.sync_sun", 0, sky_path.GetText());
            if (!sync_sun_light(
                    stage, sky_path, &err, nullptr, render_time_code)) {
                spdlog::warn("[hosek_sky] sun sync failed: {}", err);
            }
        }
        pending_sun_syncs_.clear();
    }

    // Update physics system
    if (physics_system_) {
        physics_system_->update(registry_, ellapsed_time);
    }

    // Per-prim dynamic logic (geometry node graphs / modifier stacks).
    // Drivers are discovered once (seeding + USD notices, see
    // attach_dynamic_logic) and live as ECS components instead of the
    // legacy per-frame Traverse + animatable_prims map. Runs BEFORE the
    // character system: a brain graph on a character prim authors its move
    // intent here, and the body consumes it in the same tick.
    std::vector<animation::WithDynamicLogicPrim*> graph_drivers;
    for (auto&& [entity, dynamic_logic] :
         registry_.view<ecs::DynamicLogicComponent>().each()) {
        graph_drivers.push_back(dynamic_logic.logic.get());
    }
    animation::WithDynamicLogicPrim::update_all(graph_drivers, ellapsed_time);

    // Camera rig: scene-driven follow + input integration (raw events were
    // forwarded by the viewport between ticks), then the camera lock —
    // bidirectional sync between the rig and the locked scene camera with
    // user-interaction-wins arbitration. Runs BEFORE the character system
    // so gameplay consumes the same-tick view frame.
    if (camera_rig_) {
        camera_rig_->Animate(ellapsed_time);

        auto lock_result = camera::CameraLockSystem::update(
            *camera_rig_, stage, render_time_code, auto_key_);
        if (lock_result.keyed) {
            ++animation_revision_;
        }

        if (input_state_) {
            publish_view_frame();
        }
    }

    // Update character controllers (gameplay layer). Runs every tick,
    // independent of the render_time gate: gameplay advances with wall
    // clock even when the simulation timeline is paused.
    if (character_system_ && input_state_) {
        character_system_->update(
            registry_,
            stage,
            get_modifier_layer(),
            *input_state_,
            ellapsed_time);
    }

    // Update global time code
    auto current = current_time_code.GetValue();
    current += ellapsed_time;
    current_time_code = pxr::UsdTimeCode(current);
}

void Stage::finish_tick()
{
}

pxr::UsdTimeCode Stage::get_current_time()
{
    return current_time_code;
}

void Stage::set_current_time(pxr::UsdTimeCode time)
{
    current_time_code = time;
}

pxr::UsdTimeCode Stage::get_render_time()
{
    return render_time_code;
}

void Stage::set_render_time(pxr::UsdTimeCode time)
{
    RZ_UI_EVENT("timeline.scrub", "time={}", time.GetValue());
    render_time_code = time;
}

template<typename T>
T Stage::create_prim(const pxr::SdfPath& path, const std::string& baseName)
    const
{
    int id = 0;
    while (stage->GetPrimAtPath(
        path.AppendPath(pxr::SdfPath(baseName + "_" + std::to_string(id))))) {
        id++;
    }
    auto a = T::Define(
        stage,
        path.AppendPath(pxr::SdfPath(baseName + "_" + std::to_string(id))));
#if SAVE_ALL_THE_TIME
    stage->Save();
#endif
    return a;
}

pxr::UsdPrim Stage::add_prim(const pxr::SdfPath& path)
{
    return stage->DefinePrim(path);
}

pxr::UsdShadeMaterial Stage::create_material(const pxr::SdfPath& path)
{
    auto material = create_prim<pxr::UsdShadeMaterial>(path, "material");

    // Use config: prefix so shader_path is automatically forwarded via
    // HdMaterialNetworkMap::config in all USD versions (25.05 and 26.x)
    material.GetPrim()
        .CreateAttribute(
            pxr::TfToken("config:shader_path"),
            pxr::SdfValueTypeNames->String,
            /*custom=*/false)
        .Set(std::string(""));

    return material;
}

pxr::UsdGeomSphere Stage::create_sphere(const pxr::SdfPath& path)
{
    auto sphere = create_prim<pxr::UsdGeomSphere>(path, "sphere");
    auto prim = sphere.GetPrim();

    // Create corresponding entity directly
    // Prevent USD notice mechanism from also triggering creation (through
    // duplicate check)
    if (prim.IsValid() && find_entity_by_path(prim.GetPath()) == entt::null) {
        on_prim_added(prim);
    }

    return sphere;
}

pxr::UsdGeomCylinder Stage::create_cylinder(const pxr::SdfPath& path)
{
    auto cylinder = create_prim<pxr::UsdGeomCylinder>(path, "cylinder");
    auto prim = cylinder.GetPrim();
    if (prim.IsValid() && find_entity_by_path(prim.GetPath()) == entt::null) {
        on_prim_added(prim);
    }
    return cylinder;
}

pxr::UsdGeomCube Stage::create_cube(const pxr::SdfPath& path)
{
    auto cube = create_prim<pxr::UsdGeomCube>(path, "cube");
    auto prim = cube.GetPrim();
    if (prim.IsValid() && find_entity_by_path(prim.GetPath()) == entt::null) {
        on_prim_added(prim);
    }
    return cube;
}

pxr::UsdGeomXform Stage::create_xform(const pxr::SdfPath& path)
{
    auto xform = create_prim<pxr::UsdGeomXform>(path, "xform");
    auto prim = xform.GetPrim();
    if (prim.IsValid() && find_entity_by_path(prim.GetPath()) == entt::null) {
        on_prim_added(prim);
    }
    return xform;
}

pxr::UsdGeomMesh Stage::create_mesh(const pxr::SdfPath& path)
{
    auto mesh = create_prim<pxr::UsdGeomMesh>(path, "mesh");
    auto prim = mesh.GetPrim();
    if (prim.IsValid() && find_entity_by_path(prim.GetPath()) == entt::null) {
        on_prim_added(prim);
    }
    return mesh;
}

pxr::UsdLuxRectLight Stage::create_rect_light(const pxr::SdfPath& path) const
{
    auto light = create_prim<pxr::UsdLuxRectLight>(path, "rect_light");
    light.GetIntensityAttr().Set(1.0f);
    light.GetWidthAttr().Set(2.0f);
    light.GetHeightAttr().Set(2.0f);

    auto xform = pxr::UsdGeomXformable(light);
    pxr::GfMatrix4d matrix;
    matrix.SetTranslate(pxr::GfVec3d(0.0, 0.0, 1.0));
    xform.MakeMatrixXform().Set(matrix);

    return light;
}

pxr::UsdLuxDistantLight Stage::create_distant_light(
    const pxr::SdfPath& path) const
{
    auto light = create_prim<pxr::UsdLuxDistantLight>(path, "distant_light");
    light.GetIntensityAttr().Set(1.0f);
    light.GetAngleAttr().Set(0.5f);

    auto xform = pxr::UsdGeomXformable(light);
    pxr::GfMatrix4d matrix;
    matrix.SetRotate(pxr::GfRotation(pxr::GfVec3d(1.0, 0.0, 0.0), 180.0));
    xform.MakeMatrixXform().Set(matrix);

    return light;
}

pxr::UsdLuxDiskLight Stage::create_disk_light(const pxr::SdfPath& path) const
{
    auto light = create_prim<pxr::UsdLuxDiskLight>(path, "disk_light");
    light.GetIntensityAttr().Set(1.0f);
    light.GetRadiusAttr().Set(1.0f);

    auto xform = pxr::UsdGeomXformable(light);
    pxr::GfMatrix4d matrix;
    matrix.SetTranslate(pxr::GfVec3d(0.0, 0.0, 2.0));
    xform.MakeMatrixXform().Set(matrix);

    return light;
}

pxr::UsdLuxDomeLight Stage::create_dome_light(const pxr::SdfPath& path) const
{
    auto light = create_prim<pxr::UsdLuxDomeLight>(path, "dome_light");
    light.GetIntensityAttr().Set(1.0f);

    light.GetTextureFileAttr().Set(
        pxr::SdfAssetPath("usd/hd_RUZINO/resources/textures/default_dome.png"));

    // Hydra dirties the light when an inputs: attribute changes. A bare
    // shader_path is readable but editing it does not cause a light sync.
    auto shader_path_attr = light.GetPrim().CreateAttribute(
        pxr::TfToken("inputs:shader_path"), pxr::SdfValueTypeNames->String, false);
    shader_path_attr.Set(std::string(""));  // Empty by default

    return light;
}

pxr::UsdPrim Stage::create_sky_rig(const pxr::SdfPath& path) const
{
    int id = 0;
    pxr::SdfPath sky_path;
    do {
        sky_path =
            path.AppendPath(pxr::SdfPath("sky_" + std::to_string(id)));
        ++id;
    } while (stage->GetPrimAtPath(sky_path));

    // Codeless schema (RuzinoSky plugInfo): no generated C++ class, so the
    // rig is defined by type name. turbidity / groundAlbedo / shader_path
    // resolve from the schema fallbacks — authoring shader_path would
    // shadow the fallback that ACTIVATES the Hosek sky.
    pxr::UsdPrim sky =
        stage->DefinePrim(sky_path, pxr::TfToken("HosekWilkieSky"));

    // Author the sun direction explicitly (same value as the fallback):
    // the resulting notice seeds the rig's first sync on the next tick.
    sky.CreateAttribute(
           pxr::TfToken("inputs:sunDirection"), pxr::SdfValueTypeNames->Float3)
        .Set(pxr::GfVec3f(0.5f, 0.7f, 0.5f));

    // The rig's sun. Its direction is owned by stage/hosek_sky.cpp from
    // here on; only intensity/aperture are prim defaults (intensity 8
    // matches the sun-binding render tests' convention).
    pxr::UsdLuxDistantLight sun = pxr::UsdLuxDistantLight::Define(
        stage, sky_path.AppendChild(pxr::TfToken("Sun")));
    sun.GetIntensityAttr().Set(8.0f);
    sun.GetAngleAttr().Set(0.5f);

    return sky;
}

void Stage::remove_prim(const pxr::SdfPath& path)
{
    // Drop the entity (with its driver components) up front; the
    // PrimRemoved notice would perform the same cleanup.
    auto entity = find_entity_by_path(path);
    if (entity != entt::null) {
        registry_.destroy(entity);
        entity_to_path_.erase(entity);
        path_to_entity_.erase(path);
    }

    stage->RemovePrim(path);  // This operation is in fact not recommended! In
                              // Omniverse applications, they set the prim to
                              // invisible instead of removing it.

    // Also remove the corresponding spec from the session/modifier layer
    // so stale 'over' opinions don't keep the prim alive in the renderer
    auto session_layer = stage->GetSessionLayer();
    if (session_layer) {
        auto spec = session_layer->GetPrimAtPath(path);
        if (spec) {
            pxr::SdfBatchNamespaceEdit edit;
            edit.Add(path, pxr::SdfPath());
            session_layer->Apply(edit);
        }
    }

#if SAVE_ALL_THE_TIME
    stage->Save();
#endif
}

std::string Stage::stage_content() const
{
    std::string str;
    stage->GetRootLayer()->ExportToString(&str);
    return str;
}

std::string Stage::traverse_stage(int max_depth) const
{
    std::stringstream ss;
    ss << "Stage traversal (max_depth=" << max_depth << "):\n";

    if (!stage) {
        ss << "  Stage is null\n";
        return ss.str();
    }

    std::function<void(const pxr::UsdPrim&, int)> traverse;
    traverse = [&](const pxr::UsdPrim& prim, int depth) {
        if (max_depth >= 0 && depth > max_depth)
            return;

        std::string indent(depth * 2, ' ');
        ss << indent << prim.GetPath().GetString()
           << " (type: " << prim.GetTypeName() << ")\n";

        for (const auto& child : prim.GetChildren()) {
            traverse(child, depth + 1);
        }
    };

    traverse(stage->GetPseudoRoot(), 0);
    return ss.str();
}

pxr::UsdStageRefPtr Stage::get_usd_stage() const
{
    return stage;
}

void Stage::save_string_to_usd(
    const pxr::SdfPath& path,
    const std::string& data)
{
    auto prim = stage->GetPrimAtPath(path);
    if (!prim) {
        return;
    }

    auto attr = prim.CreateAttribute(
        pxr::TfToken("node_json"), pxr::SdfValueTypeNames->String);
    attr.Set(data);
#if SAVE_ALL_THE_TIME
    stage->Save();
#endif
}

std::string Stage::load_string_from_usd(const pxr::SdfPath& path)
{
    auto prim = stage->GetPrimAtPath(path);
    if (!prim) {
        return "";
    }

    auto attr = prim.GetAttribute(pxr::TfToken("node_json"));
    if (!attr) {
        return "";
    }

    std::string data;
    attr.Get(&data);
    return data;
}

void Stage::save_open_editors(const std::vector<std::string>& entries)
{
    auto meta_path = pxr::SdfPath("/__RuzinoMetadata__");
    auto prim = stage->DefinePrim(meta_path);
    // Editor state, not scene content — keep it out of the stage tree and
    // out of prim discovery (same convention as the camera rig's hidden
    // /metadata prim).
    if (!prim.IsHidden())
        prim.SetMetadata(pxr::TfToken("hidden"), true);

    auto attr = prim.CreateAttribute(
        pxr::TfToken("open_editors"), pxr::SdfValueTypeNames->StringArray);
    pxr::VtArray<std::string> arr(entries.begin(), entries.end());
    attr.Set(arr);
}

std::vector<std::string> Stage::load_open_editors()
{
    auto meta_path = pxr::SdfPath("/__RuzinoMetadata__");
    auto prim = stage->GetPrimAtPath(meta_path);
    if (!prim) {
        return {};
    }
    // Files saved before this prim was marked hidden: hide it in-session
    // so it doesn't show up in the tree either.
    if (!prim.IsHidden())
        prim.SetMetadata(pxr::TfToken("hidden"), true);

    auto attr = prim.GetAttribute(pxr::TfToken("open_editors"));
    if (!attr) {
        return {};
    }

    pxr::VtArray<std::string> arr;
    attr.Get(&arr);
    return std::vector<std::string>(arr.begin(), arr.end());
}

void Stage::import_usd_as_payload(
    const std::string& path_string,
    const pxr::SdfPath& sdf_path)
{
    auto prim = stage->GetPrimAtPath(sdf_path);
    if (!prim) {
        return;
    }

    // bring the usd file into the stage with payload

    auto paylaods = prim.GetPayloads();
    paylaods.AddPayload(pxr::SdfPayload(path_string));
#if SAVE_ALL_THE_TIME
    stage->Save();
#endif
}

void Stage::import_usd_as_reference(
    const std::string& path_string,
    const pxr::SdfPath& sdf_path)
{
    auto prim = stage->GetPrimAtPath(sdf_path);
    if (!prim) {
        return;
    }

    // bring the usd file into the stage with reference

    auto references = prim.GetReferences();
    references.AddReference(pxr::SdfReference(path_string));
}

void Stage::import_materialx(
    const std::string& path_string,
    const pxr::SdfPath& sdf_path)
{
    try {
        auto doc = pxr::UsdMtlxReadDocument(path_string);
        if (!doc) {
            spdlog::error("import_materialx: could not read {}", path_string);
            return;
        }
        // Import into the ROOT layer — an import adds scene content, not an
        // editing override (the session layer / modifier sidecar is for
        // non-destructive edits, see docs/modifier_architecture.md).
        pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
        // externalPath is only used when the document defines looks; it then
        // hosts a LookVariant set. Pointing it at the import root keeps the
        // look machinery self-contained under the requested prim.
        pxr::UsdMtlxRead(doc, stage, sdf_path, sdf_path);
        spdlog::info(
            "import_materialx: imported {} into {}",
            path_string,
            sdf_path.GetString());
    }
    catch (const std::exception& x) {
        // MaterialX read/parse errors surface as mx::Exception (a
        // std::exception subclass) from UsdMtlxReadDocument/readFromXmlFile.
        spdlog::error(
            "import_materialx: MaterialX read failed for {}: {}",
            path_string,
            x.what());
    }
}

std::unique_ptr<Stage> create_global_stage(const std::string& usd_name)
{
    return std::make_unique<Stage>(usd_name);
}

std::unique_ptr<Stage> create_custom_global_stage(const std::string& filename)
{
    return std::make_unique<Stage>(filename);
}

uint64_t Stage::graph_cook_count(const std::string& path) const
{
    auto it = path_to_entity_.find(pxr::SdfPath(path));
    if (it == path_to_entity_.end())
        return 0;
    auto driver = registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    return driver ? driver->logic->cook_count() : 0;
}

std::string Stage::graph_cook_error(const std::string& path) const
{
    auto it = path_to_entity_.find(pxr::SdfPath(path));
    if (it == path_to_entity_.end())
        return "Unknown prim";
    auto driver = registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    if (!driver)
        return "Missing graph driver";
    auto status = driver->logic->cook_status();
    return status ? status->error : std::string{};
}

std::shared_ptr<const GraphCookStatus> Stage::graph_cook_status(
    const pxr::SdfPath& path) const
{
    if (!animation::WithDynamicLogicPrim::is_static_graph(
            stage->GetPrimAtPath(path)))
        return nullptr;
    auto it = path_to_entity_.find(path);
    if (it != path_to_entity_.end()) {
        if (auto* driver =
                registry_.try_get<ecs::DynamicLogicComponent>(it->second)) {
            if (auto status = driver->logic->cook_status())
                return status;
            static const auto pending =
                std::make_shared<const GraphCookStatus>();
            return pending;
        }
    }
    static const auto missing =
        std::make_shared<const GraphCookStatus>(GraphCookStatus{
            0, 0, "Missing graph driver. Check the Animatable attribute." });
    return missing;
}

bool Stage::request_graph_cook(const pxr::SdfPath& path)
{
    auto it = path_to_entity_.find(path);
    if (it == path_to_entity_.end() ||
        !animation::WithDynamicLogicPrim::is_static_graph(
            stage->GetPrimAtPath(path)))
        return false;
    auto* driver = registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    if (!driver)
        return false;
    driver->logic->request_cook();
    return true;
}

bool Stage::export_graph_output(
    const pxr::SdfPath& path,
    const std::string& port,
    const std::string& attribute)
{
    if (!attribute.starts_with("outputs:") ||
        !pxr::SdfPath::IsValidNamespacedIdentifier(attribute))
        return false;
    auto it = path_to_entity_.find(path);
    auto prim = stage->GetPrimAtPath(path);
    if (it == path_to_entity_.end() ||
        !animation::WithDynamicLogicPrim::is_static_graph(prim))
        return false;
    auto* driver = registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    if (!driver)
        return false;
    auto value = driver->logic->output_value(port);
    if (value.IsEmpty())
        return false;
    const auto type = pxr::SdfGetValueTypeNameForValue(value);
    pxr::TfToken name(attribute);
    auto attr = prim.GetAttribute(name);
    if (!attr) {
        if (prim.HasProperty(name))
            return false;
        attr = prim.CreateAttribute(name, type, true);
    }
    if (!attr || attr.GetTypeName() != type || attr.HasAuthoredConnections() ||
        attr.GetNumTimeSamples())
        return false;
    return attr.Set(value);
}

bool Stage::get_prim_time_info(
    const pxr::SdfPath& path,
    pxr::UsdTimeCode& current_time,
    pxr::UsdTimeCode& render_time) const
{
    auto it = path_to_entity_.find(path);
    if (it == path_to_entity_.end()) {
        return false;
    }

    const auto* component =
        registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    if (!component) {
        return false;
    }

    current_time = component->logic->get_prim_current_time();
    render_time = component->logic->get_prim_render_time();
    return true;
}

void Stage::set_prim_render_time(
    const pxr::SdfPath& path,
    pxr::UsdTimeCode time)
{
    auto it = path_to_entity_.find(path);
    if (it == path_to_entity_.end()) {
        return;
    }

    auto* component = registry_.try_get<ecs::DynamicLogicComponent>(it->second);
    if (component) {
        component->logic->set_prim_render_time(time);
    }
}

void Stage::Save()
{
    ui_trace::Scope save("stage.save", 0);
    if (stage && !m_stage_path.empty()) {
        stage->GetRootLayer()->Save();
        spdlog::info("Stage saved to: {}", m_stage_path);

        save_modifier_layer();
    }
}

void Stage::SaveAs(const std::string& new_path)
{
    ui_trace::Scope save("stage.save_as", 0);
    if (!stage) {
        spdlog::error("No stage to save");
        return;
    }

    std::filesystem::path abs_path =
        std::filesystem::path(new_path).lexically_normal();

    // 1. Export current session layer to NEW modifier path BEFORE switching
    // stages
    auto session_layer = stage->GetSessionLayer();
    if (session_layer) {
        // Calculate new modifier path based on new_path
        std::filesystem::path new_modifier_path = abs_path;
        std::string stem = abs_path.stem().string();
        std::string ext = abs_path.extension().string();
        new_modifier_path =
            abs_path.parent_path() / (stem + "_modifiers" + ext);

        session_layer->Export(new_modifier_path.string());
        spdlog::info(
            "[Stage] Exported session layer to: {}",
            new_modifier_path.string());
    }

    // 2. Export root layer to new location
    stage->GetRootLayer()->Export(abs_path.string());
    m_stage_path = abs_path.string();

    // 3. Reset and reopen stage
    modifier_layer_ = nullptr;
    stage = pxr::UsdStage::Open(m_stage_path);
    load_modifier_layer();

    spdlog::info("Stage saved as: {}", m_stage_path);
}

std::string Stage::get_modifier_layer_path() const
{
    if (m_stage_path.empty()) {
        return "";
    }

    std::filesystem::path stage_path(m_stage_path);
    std::filesystem::path modifier_path = stage_path;
    std::string stem = stage_path.stem().string();
    std::string ext = stage_path.extension().string();
    modifier_path = stage_path.parent_path() / (stem + "_modifiers" + ext);
    return modifier_path.string();
}

pxr::SdfLayerHandle Stage::get_modifier_layer()
{
    if (!stage) {
        spdlog::error("[Stage] get_modifier_layer: stage is null");
        return nullptr;
    }

    if (!modifier_layer_) {
        modifier_layer_ = stage->GetSessionLayer();
        if (modifier_layer_) {
            spdlog::info("[Stage] Using session layer as modifier layer");
        }
        else {
            spdlog::error("[Stage] Failed to get session layer");
        }
    }

    return modifier_layer_;
}

void Stage::save_modifier_layer()
{
    if (!modifier_layer_) {
        return;
    }

    std::string modifier_path = get_modifier_layer_path();
    if (modifier_path.empty()) {
        return;
    }

    modifier_layer_->Export(modifier_path);
    spdlog::info("[Stage] Exported modifier layer to: {}", modifier_path);
}

void Stage::load_modifier_layer()
{
    std::string modifier_path = get_modifier_layer_path();

    if (modifier_path.empty() || !std::filesystem::exists(modifier_path)) {
        spdlog::info("[Stage] No modifier file to load: {}", modifier_path);
        return;
    }

    auto file_layer = pxr::SdfLayer::FindOrOpen(modifier_path);
    if (!file_layer) {
        spdlog::warn(
            "[Stage] Failed to load modifier layer: {}", modifier_path);
        return;
    }

    auto session_layer = stage->GetSessionLayer();
    if (!session_layer) {
        spdlog::error("[Stage] Failed to get session layer");
        return;
    }

    std::string content;
    file_layer->ExportToString(&content);
    session_layer->ImportFromString(content);

    spdlog::info(
        "[Stage] Imported modifier layer into session layer: {}",
        modifier_path);
}

bool Stage::OpenStage(const std::string& path)
{
    ui_trace::Scope open("stage.open", 0);
    std::filesystem::path abs_path =
        std::filesystem::path(path).lexically_normal();

    if (!std::filesystem::exists(abs_path)) {
        spdlog::error("Stage file does not exist: {}", abs_path.string());
        return false;
    }

    // Open the new stage
    auto new_stage = pxr::UsdStage::Open(abs_path.string());
    if (!new_stage) {
        spdlog::error("Failed to open stage: {}", abs_path.string());
        return false;
    }

    // Replace the current stage
    stage = new_stage;
    m_stage_path = abs_path.string();

    // Clear and load modifier layer
    modifier_layer_ = nullptr;
    load_modifier_layer();

    // Reset time codes
    current_time_code = pxr::UsdTimeCode(0.0f);
    render_time_code = pxr::UsdTimeCode(0.0f);

    // Reset ECS state: entities/components of the previous stage reference
    // prims that no longer exist.
    registry_.clear();
    entity_to_path_.clear();
    path_to_entity_.clear();

    // Re-arm notices + discovery seeding. StageListener only receives
    // notices for the stage instance it was constructed with; without
    // re-arming, prims of the newly opened stage would never produce
    // entities (the legacy per-frame Traverse used to mask this).
    install_stage_listener();
    seed_dynamic_logic_entities();
    seed_sky_rigs();

    // View rig: rebind to the new stage's /metadata prim (the previous
    // stage's rig state does not carry over) and stop playback.
    if (camera_rig_) {
        camera_rig_->unlock();
        camera_rig_->EnsureMetadataPrim(stage);
    }
    playing_ = false;
    ++animation_revision_;

    spdlog::info("Opened stage: {}", m_stage_path);
    return true;
}

// ============================================================================
// ECS Interface Implementation
// ============================================================================

entt::entity Stage::create_entity_from_prim(const pxr::UsdPrim& prim)
{
    if (!usd_sync_system_) {
        spdlog::error("[Stage] UsdSyncSystem not initialized");
        return entt::null;
    }

    if (!prim.IsValid()) {
        spdlog::error("[Stage] Invalid prim passed to create_entity_from_prim");
        return entt::null;
    }

    // Prevent duplicate creation: check if this prim's path is already in the
    // mapping
    auto it = path_to_entity_.find(prim.GetPath());
    if (it != path_to_entity_.end()) {
        return it->second;  // Already exists, return existing entity
    }

    auto entity = usd_sync_system_->create_entity_from_prim(registry_, prim);

    if (entity == entt::null) {
        spdlog::error(
            "[Stage] UsdSyncSystem failed to create entity for prim: {}",
            prim.GetPath().GetString());
        return entt::null;
    }

    // Establish mapping relationship
    entity_to_path_[entity] = prim.GetPath();
    path_to_entity_[prim.GetPath()] = entity;

    spdlog::debug(
        "[Stage] Created entity {} for prim {}",
        static_cast<uint32_t>(entity),
        prim.GetPath().GetString());

    return entity;
}

pxr::UsdPrim Stage::get_prim_from_entity(entt::entity entity)
{
    auto it = entity_to_path_.find(entity);
    if (it == entity_to_path_.end()) {
        return pxr::UsdPrim();
    }

    return stage->GetPrimAtPath(it->second);
}

entt::entity Stage::find_entity_by_path(const pxr::SdfPath& path)
{
    auto it = path_to_entity_.find(path);
    if (it == path_to_entity_.end()) {
        return entt::null;
    }

    return it->second;
}

void Stage::sync_entities_to_usd()
{
    if (!usd_sync_system_) {
        return;
    }

    // Set flag: syncing to USD, prevent circular loop from notice
    is_syncing_to_usd_ = true;
    usd_sync_system_->sync(registry_, render_time_code);
    // Clear flag
    is_syncing_to_usd_ = false;
}

void Stage::load_prims_to_ecs()
{
    if (!stage) {
        return;
    }

    // Clear existing ECS data
    registry_.clear();
    entity_to_path_.clear();
    path_to_entity_.clear();

    // Traverse all prims and create corresponding entities
    for (const auto& prim : stage->Traverse()) {
        create_entity_from_prim(prim);
    }
}

// ============================================================================
// ECS callback function implementation
// ============================================================================

void Stage::initialize_ecs_systems()
{
    // Initialize ECS systems
    animation_system_ = std::make_unique<ecs::AnimationSystem>(this);
    usd_sync_system_ = std::make_unique<ecs::UsdSyncSystem>(this);
    physics_system_ = std::make_unique<ecs::PhysicsSystem>();
    scene_query_system_ =
        std::make_unique<ecs::SceneQuerySystem>(physics_system_.get());

    // Gameplay: input snapshot + character controllers
    input_state_ = std::make_shared<input::InputState>();
    character_system_ =
        std::make_unique<character::CharacterControllerSystem>();

    // Camera rig (view camera): binds to the hidden /metadata/ViewCamera
    // prim — created on first contact, or migrated from a legacy
    // /FreeCamera (keyed ones get adopted as scene cameras, static ones
    // move onto the metadata prim).
    camera_rig_ = std::make_unique<camera::CameraRig>();
    camera_rig_->EnsureMetadataPrim(stage);

    // Initialize StageListener - fully depends on USD notice mechanism
    install_stage_listener();

    // Discovery seeding: marked prims loaded from file predate the listener
    // and would otherwise never be picked up.
    seed_dynamic_logic_entities();
    seed_sky_rigs();

    // HosekWilkieSky sun-rig linkage: notice -> bus -> deferred sync. The
    // subscriber only QUEUES the sky here — mutating the stage inside its
    // own UsdNotice dispatch aborts USD, so Stage::tick applies the sync.
    // The subscription is installed once per Stage instance (initialize
    // runs on every OpenStage); events_ is a plain member, so without the
    // guard a reopen would stack duplicate subscribers.
    if (!sun_link_subscribed_) {
        events_.subscribe_any(
            HOSEK_SKY_SUN_EDITED, [this](const std::any& payload) {
                auto sky_path = std::any_cast<pxr::SdfPath>(&payload);
                if (!sky_path) {
                    return;
                }
                if (std::find(
                        pending_sun_syncs_.begin(),
                        pending_sun_syncs_.end(),
                        *sky_path) == pending_sun_syncs_.end()) {
                    pending_sun_syncs_.push_back(*sky_path);
                }
            });
        sun_link_subscribed_ = true;
    }
}

void Stage::install_stage_listener()
{
    if (!stage) {
        return;
    }

    stage_listener_ = std::make_unique<StageListener>(stage);
    stage_listener_->SetPrimAddedCallback(
        [this](const pxr::UsdPrim& prim) { on_prim_added(prim); });
    stage_listener_->SetPrimRemovedCallback(
        [this](const pxr::SdfPath& path) { on_prim_removed(path); });
    stage_listener_->SetPrimChangedCallback([this](const pxr::SdfPath& path) {
        on_prim_changed(path);
        hosek_sky_maybe_emit(path);
    });
}

void Stage::seed_sky_rigs()
{
    sky_rigs_.clear();
    if (!stage) {
        return;
    }
    // One-time catch-up for rigs that predate the listener (loaded from
    // file); rigs created later arrive through hosek_sky_maybe_emit.
    for (const auto& prim : stage->Traverse()) {
        if (prim.GetTypeName() == pxr::TfToken("HosekWilkieSky")) {
            sky_rigs_.insert(prim.GetPath());
        }
    }
}

void Stage::seed_dynamic_logic_entities()
{
    if (!stage) {
        return;
    }

    // One-time catch-up for prims that predate the listener (loaded from
    // file); everything created later arrives through on_prim_added /
    // on_prim_changed.
    for (const auto& prim : stage->Traverse())
        on_prim_added(prim);
}

void Stage::attach_dynamic_logic(const pxr::UsdPrim& prim)
{
    if (!prim.IsValid() ||
        !animation::WithDynamicLogicPrim::is_animatable(prim)) {
        return;
    }

    auto entity = find_entity_by_path(prim.GetPath());
    if (entity == entt::null) {
        entity = create_entity_from_prim(prim);
    }
    if (entity == entt::null ||
        registry_.all_of<ecs::DynamicLogicComponent>(entity)) {
        return;
    }

    registry_.emplace<ecs::DynamicLogicComponent>(entity, prim, this);
    spdlog::debug(
        "[Stage] Attached dynamic logic to prim {}",
        prim.GetPath().GetString());
}

void Stage::attach_character(const pxr::UsdPrim& prim)
{
    if (!character::CharacterControllerSystem::is_character_prim(prim)) {
        return;
    }

    auto entity = find_entity_by_path(prim.GetPath());
    if (entity == entt::null) {
        entity = create_entity_from_prim(prim);
    }
    if (entity == entt::null ||
        registry_.all_of<character::CharacterControllerComponent>(entity)) {
        return;
    }

    auto& component =
        registry_.emplace<character::CharacterControllerComponent>(entity);
    component.root_prim = prim;
    if (character_system_) {
        character_system_->init_character(component);
    }
    spdlog::debug(
        "[Stage] Attached character controller to prim {}",
        prim.GetPath().GetString());
}

void Stage::attach_camera(const pxr::UsdPrim& prim)
{
    if (!prim || !prim.IsA<pxr::UsdGeomCamera>())
        return;

    auto entity = find_entity_by_path(prim.GetPath());

    if (prim.IsHidden()) {
        // Hidden camera prims are editor state (a migrated legacy
        // /FreeCamera, the rig's own storage) — never a scene camera.
        if (entity != entt::null) {
            registry_.remove<ecs::CameraComponent>(entity);
        }
        return;
    }

    if (entity == entt::null) {
        entity = create_entity_from_prim(prim);
    }
    if (entity == entt::null)
        return;

    bool is_main = false;
    prim.GetAttribute(pxr::TfToken("camera:main")).Get(&is_main);
    if (auto* existing = registry_.try_get<ecs::CameraComponent>(entity)) {
        existing->camera = pxr::UsdGeomCamera(prim);
        existing->is_main = is_main;
    }
    else {
        auto& comp = registry_.emplace<ecs::CameraComponent>(entity);
        comp.camera = pxr::UsdGeomCamera(prim);
        comp.is_main = is_main;
        spdlog::debug(
            "[Stage] Attached scene camera {}", prim.GetPath().GetString());
    }
}

std::pair<double, double> Stage::playback_time_code_range() const
{
    if (!stage)
        return { 0.0, 0.0 };
    if (stage->HasAuthoredTimeCodeRange()) {
        return { stage->GetStartTimeCode(), stage->GetEndTimeCode() };
    }
    // Historical default: 0..10. The editor treats time codes as SECONDS
    // (frames = tc * tps exist only as the dope sheet's display layer;
    // SetFrameRange writes tc = frame / tps), so the default range is 10
    // CODES = 10 seconds — NOT 10*tps, which made playback sweep 24x too
    // fast.
    return { 0.0, 10.0 };
}

void Stage::advance_playback(float dt)
{
    if (!stage)
        return;
    auto [start, end] = playback_time_code_range();
    if (end <= start) {
        render_time_code = pxr::UsdTimeCode(start);
        return;
    }
    // Real time under the editor's tc-as-seconds convention: one time code
    // per wall-clock second (the old UI-frame-coupled 1/60-per-frame
    // advance was the same rate, just frame-rate dependent).
    double t = render_time_code.GetValue() + double(dt);
    if (t >= end)
        t = start + std::fmod(t - start, end - start);
    render_time_code = pxr::UsdTimeCode(t);
}

void Stage::publish_view_frame()
{
    if (!camera_rig_ || !camera_rig_->camera())
        return;
    // Ground-projected forward direction (+Y fallback when looking
    // straight down/up), so gameplay movement is camera-relative.
    pxr::GfVec3d dir = camera_rig_->camera()->GetDir();
    dir[2] = 0.0;
    if (dir.GetLength() < 1e-6) {
        dir = pxr::GfVec3d(0, 1, 0);
    }
    dir.Normalize();
    pxr::GfVec3d right =
        pxr::GfCross(dir, pxr::GfVec3d(0, 0, 1)).GetNormalized();
    input_state_->set_view_frame(
        static_cast<float>(dir[0]),
        static_cast<float>(dir[1]),
        static_cast<float>(right[0]),
        static_cast<float>(right[1]));
}

std::vector<pxr::SdfPath> Stage::get_scene_cameras() const
{
    std::vector<pxr::SdfPath> out;
    for (auto&& [entity, comp] :
         registry_.view<ecs::CameraComponent>().each()) {
        out.push_back(comp.camera.GetPath());
    }
    std::sort(out.begin(), out.end());
    auto main = get_main_camera();
    if (!main.IsEmpty()) {
        auto it = std::find(out.begin(), out.end(), main);
        if (it != out.end())
            std::rotate(out.begin(), it, it + 1);
    }
    return out;
}

pxr::SdfPath Stage::get_main_camera() const
{
    pxr::SdfPath fallback;
    for (auto&& [entity, comp] :
         registry_.view<ecs::CameraComponent>().each()) {
        if (comp.is_main)
            return comp.camera.GetPath();
        if (fallback.IsEmpty())
            fallback = comp.camera.GetPath();
    }
    return fallback;
}

void Stage::set_main_camera(const pxr::SdfPath& path)
{
    if (!stage)
        return;
    pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
    for (auto&& [entity, comp] :
         registry_.view<ecs::CameraComponent>().each()) {
        bool is_main = comp.camera.GetPath() == path;
        comp.is_main = is_main;
        comp.camera.GetPrim()
            .CreateAttribute(
                pxr::TfToken("camera:main"),
                pxr::SdfValueTypeNames->Bool,
                /*custom=*/false)
            .Set(is_main);
    }
}

pxr::SdfPath Stage::create_camera_from_view()
{
    if (!stage || !camera_rig_ || !camera_rig_->camera())
        return pxr::SdfPath();

    int id = 0;
    pxr::SdfPath path;
    do {
        path = pxr::SdfPath("/Cameras/camera_" + std::to_string(id));
        ++id;
    } while (stage->GetPrimAtPath(path));

    auto cam = pxr::UsdGeomCamera::Define(stage, path);
    {
        pxr::UsdEditContext edit_ctx(stage, stage->GetRootLayer());
        camera::xform::AuthorLocalTransform(
            cam,
            camera_rig_->camera()->GetCameraToWorldMatrix(),
            pxr::UsdTimeCode::Default());
    }

    if (find_entity_by_path(path) == entt::null) {
        on_prim_added(cam.GetPrim());
    }
    attach_camera(cam.GetPrim());
    set_main_camera(path);
    camera_rig_->lock_to(path);
    spdlog::info(
        "[Stage] Created scene camera {} from the current view (locked)",
        path.GetString());
    return path;
}

// HosekWilkieSky edits ride the same ObjectsChanged notices as everything
// else; broadcast them on the stage bus for the sun-rig linkage (and any
// other sky-aware UI). Only the SKY prim is broadcast — the linkage writes
// the CHILD DistantLight, whose notices are filtered out here, so the sync
// cannot feed back into itself.
void Stage::hosek_sky_maybe_emit(const pxr::SdfPath& path)
{
    if (!stage) {
        return;
    }
    pxr::UsdPrim prim = stage->GetPrimAtPath(path.GetPrimPath());
    if (prim && prim.GetTypeName() == pxr::TfToken("HosekWilkieSky")) {
        // Any change touching the sky proves the rig exists — keep the
        // discovered set (tick's playback follow) current as a side effect.
        sky_rigs_.insert(prim.GetPath());
        RZ_UI_EVENT("sky.notice", "{}", path.GetText());
        events_.emit_any(HOSEK_SKY_SUN_EDITED, std::any(path.GetPrimPath()));
    }
}

void Stage::on_prim_added(const pxr::UsdPrim& prim)
{
    // Hidden prims (the camera rig's /metadata subtree, a migrated legacy
    // /FreeCamera) are editor state, not scene content — no entities.
    if (prim.IsHidden())
        return;

    // Create entity for the newly added prim (idempotent: checks the
    // path_to_entity_ map internally)
    create_entity_from_prim(prim);

    // Discovery: attach driver components when the new prim is marked.
    attach_dynamic_logic(prim);
    attach_character(prim);
    attach_camera(prim);
}

void Stage::on_prim_removed(const pxr::SdfPath& path)
{
    // A removed sky prim leaves the discovered rig set (its child light is
    // removed with it).
    sky_rigs_.erase(path.GetPrimPath());

    // Delete corresponding entity
    auto entity = find_entity_by_path(path);
    if (entity != entt::null) {
        registry_.destroy(entity);
        entity_to_path_.erase(entity);
        path_to_entity_.erase(path);
    }

    // Deleting the locked camera (or an ancestor of it) must drop the lock:
    // CameraLockSystem would silently no-op on the missing prim while the
    // Camera menu keeps showing it locked.
    if (camera_rig_ && camera_rig_->locked() &&
        camera_rig_->locked_to().HasPrefix(path)) {
        camera_rig_->unlock();
    }
}

void Stage::on_prim_changed(const pxr::SdfPath& path)
{
    // Prevent circular loop: if syncing to USD, don't handle notice (because
    // this change was triggered by sync)
    if (is_syncing_to_usd_) {
        return;
    }

    auto prim = stage->GetPrimAtPath(path);
    if (!prim) {
        return;
    }

    // Discovery: this change may be the one that marks the prim (authoring
    // `Animatable` or `character:controller`, or adding a node graph).
    attach_dynamic_logic(prim);
    attach_character(prim);
    if (auto it = path_to_entity_.find(path); it != path_to_entity_.end()) {
        if (auto* driver =
                registry_.try_get<ecs::DynamicLogicComponent>(it->second))
            driver->logic->invalidate_graph_source();
    }

    // Camera refresh: `camera:main` marker edits and hidden toggles (the
    // legacy /FreeCamera is hidden by the rig migration).
    attach_camera(prim);

    // Find or create entity
    auto entity = find_entity_by_path(path);
    if (entity == entt::null) {
        // If it's a geometry prim, automatically create entity
        if (prim.IsA<pxr::UsdGeomMesh>()) {
            entity = create_entity_from_prim(prim);
            spdlog::info(
                "[Stage] Auto-created entity for changed geometry prim: {}",
                path.GetString());
        }
        else {
            return;
        }
    }

    // If it's a geometry prim, sync from USD to GeometryComponent
    if (prim.IsA<pxr::UsdGeomMesh>()) {
        auto& usd_comp = registry_.get<ecs::UsdPrimComponent>(entity);

        // Create or get GeometryComponent
        if (!registry_.all_of<ecs::GeometryComponent>(entity)) {
            auto geometry = std::make_shared<Geometry>();
            registry_.emplace<ecs::GeometryComponent>(entity, geometry);
        }

        auto& geom_comp = registry_.get<ecs::GeometryComponent>(entity);
        if (!geom_comp.geometry) {
            geom_comp.geometry = std::make_shared<Geometry>();
        }

        // Sync from USD to Geometry
        usd_comp.sync_to_geometry(*geom_comp.geometry);

        // Mark as dirty, needs geometry update
        if (!registry_.all_of<ecs::DirtyComponent>(entity)) {
            registry_.emplace<ecs::DirtyComponent>(entity);
        }
        auto& dirty = registry_.get<ecs::DirtyComponent>(entity);
        dirty.needs_geometry_update = true;

        spdlog::info(
            "[Stage] Synced geometry from USD for prim: {}", path.GetString());
    }

    // For other types of prims (such as Sphere, Cube, etc.), also mark as dirty
    else if (prim.IsA<pxr::UsdGeomGprim>()) {
        if (!registry_.all_of<ecs::DirtyComponent>(entity)) {
            registry_.emplace<ecs::DirtyComponent>(entity);
        }
        auto& dirty = registry_.get<ecs::DirtyComponent>(entity);
        dirty.needs_geometry_update = true;

        spdlog::debug("[Stage] Marked prim as dirty: {}", path.GetString());
    }
}

// Explicit template instantiation for UsdLuxSphereLight (needed for Linux
// linking)
#include <pxr/usd/usdLux/sphereLight.h>
template pxr::UsdLuxSphereLight Stage::create_prim<pxr::UsdLuxSphereLight>(
    const pxr::SdfPath&,
    const std::string&) const;

RUZINO_NAMESPACE_CLOSE_SCOPE
