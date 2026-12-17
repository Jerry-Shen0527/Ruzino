/**
 * @file stage.cpp
 * @brief Python bindings for Stage with USD interoperability support
 *
 * This module provides:
 * 1. nanobind bindings for Stage class
 * 2. USD interoperability between Boost.Python (pxr) and nanobind
 * 3. Bridge functions using BOTH Boost.Python and nanobind
 *
 * CRITICAL: This file uses BOTH binding systems to enable true interop!
 */

// CRITICAL: Undefine min/max macros BEFORE any includes
// Even with NOMINMAX, sometimes these macros leak through
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// IMPORTANT: Include standard library headers BEFORE boost/python.hpp
// to avoid macro conflicts (especially std::numeric_limits<>::max())
#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <algorithm>
#include <cstddef>
#include <limits>

// Boost.Python headers for interop
// CRITICAL: USD uses renamed Boost (pxr_boost) not standard boost
// We need to use pxr namespace aliases
#define BOOST_PYTHON_NAMESPACE pxr_boost::python
#include <pxr/base/tf/pyUtils.h>
#include <pxr/base/tf/refPtr.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/usd/usd/stage.h>

#include <entt/meta/factory.hpp>
#include <entt/meta/meta.hpp>
#include <pxr/external/boost/python.hpp>
#include <pxr/external/boost/python/extract.hpp>
#include <pxr/external/boost/python/object.hpp>

#include "GCore/geom_payload.hpp"
#include "nodes/core/api.hpp"
#include "stage/hosek_sky.h"
#include "stage/stage.hpp"

// Need animation.h for Stage implementation details
#include "stage/animation.h"

namespace nb = nanobind;
namespace bp = pxr::pxr_boost::python;  // USD uses renamed Boost
using namespace Ruzino;

/**
 * CRITICAL FUNCTION: Extract UsdStageRefPtr from pxr.Usd.Stage (Boost.Python
 * object)
 *
 * This is the MAGIC that makes interop work!
 * pxr.Usd.Stage is a Boost.Python wrapper around pxr::UsdStageRefPtr.
 * We need to extract the C++ pointer from the Boost.Python object.
 */
pxr::UsdStageRefPtr extract_stage_from_boost_python(PyObject* py_stage)
{
    try {
        // Create Boost.Python object wrapper
        bp::object stage_obj(bp::handle<>(bp::borrowed(py_stage)));

        // Try to extract as TfWeakPtr<UsdStage> first (what pxr actually uses)
        bp::extract<pxr::TfWeakPtr<pxr::UsdStage>> weak_extractor(stage_obj);
        if (weak_extractor.check()) {
            auto weak_ptr = weak_extractor();
            // Convert TfWeakPtr to UsdStageRefPtr
            return pxr::TfCreateRefPtrFromProtectedWeakPtr(weak_ptr);
        }

        // Alternative: Try direct UsdStageRefPtr extraction
        bp::extract<pxr::UsdStageRefPtr> ref_extractor(stage_obj);
        if (ref_extractor.check()) {
            return ref_extractor();
        }

        throw std::runtime_error(
            "Could not extract UsdStageRefPtr from Python object");
    }
    catch (const std::exception& e) {
        throw std::runtime_error(
            std::string(
                "Failed to extract USD stage from Boost.Python object: ") +
            e.what());
    }
}

/**
 * CRITICAL FUNCTION: Convert UsdStageRefPtr to pxr.Usd.Stage (Boost.Python
 * object)
 *
 * This creates a Boost.Python wrapper that can be used with pxr module.
 */
PyObject* wrap_stage_with_boost_python(const pxr::UsdStageRefPtr& stage)
{
    try {
        // Use pxr's own conversion from C++ to Python
        // This creates a proper pxr.Usd.Stage object
        return pxr::TfPyObject(stage).ptr();
    }
    catch (const std::exception& e) {
        throw std::runtime_error(
            std::string("Failed to wrap USD stage with Boost.Python: ") +
            e.what());
    }
}

NB_MODULE(stage_py, m)
{
    m.doc() =
        "Stage module with TRUE USD interoperability (Boost.Python + nanobind)";
    nb::class_<GeomPayload>(m, "GeomPayload")
        .def(nb::init<>())
        // Don't bind USD types directly - they cause cross-binding issues
        .def_rw("pick", &GeomPayload::pick, "Pick event data")
        .def_rw(
            "delta_time", &GeomPayload::delta_time, "Delta time for simulation")
        .def_rw(
            "has_simulation",
            &GeomPayload::has_simulation,
            "Whether simulation is available")
        .def_rw(
            "is_simulating",
            &GeomPayload::is_simulating,
            "Whether currently simulating")
        .def_rw(
            "stage_filepath_", &GeomPayload::stage_filepath_, "Stage file path")
        .def_rw(
            "is_modifier_mode",
            &GeomPayload::is_modifier_mode,
            "Whether in modifier mode")
        .def_rw(
            "current_modifier_index",
            &GeomPayload::current_modifier_index,
            "Current modifier index in stack")
        // Brush state (viewport brush tool input). brush_point is a glm::vec3;
        // since glm::vec3 isn't bound in this module, expose it via a property
        // that accepts/returns a Python tuple (x, y, z).
        .def_prop_rw(
            "brush_point",
            [](const GeomPayload& p) {
                return nb::make_tuple(
                    p.brush_point.x, p.brush_point.y, p.brush_point.z);
            },
            [](GeomPayload& p, nb::handle value) {
                auto t = nb::cast<nb::tuple>(value);
                p.brush_point = glm::vec3(
                    nb::cast<float>(t[0]),
                    nb::cast<float>(t[1]),
                    nb::cast<float>(t[2]));
            },
            "Brush world position as (x, y, z)")
        .def_rw(
            "brush_time",
            &GeomPayload::brush_time,
            "Seconds since brush stroke start")
        .def_rw(
            "brush_active",
            &GeomPayload::brush_active,
            "Whether the brush pen is currently down")
        .def_rw(
            "brush_new_point",
            &GeomPayload::brush_new_point,
            "Whether a new brush sample arrived this frame");

    // Helper to set modifier layer on payload
    m.def(
        "set_payload_modifier_layer",
        [](GeomPayload& payload, nb::handle py_layer) {
            if (py_layer.is_none()) {
                payload.modifier_layer = nullptr;
                return;
            }
            // Try to extract SdfLayerHandle from pxr.Sdf.Layer
            // pxr.Sdf.Layer is a Boost.Python wrapper
            try {
                bp::object layer_obj(
                    bp::handle<>(bp::borrowed(py_layer.ptr())));
                bp::extract<pxr::SdfLayerHandle> extractor(layer_obj);
                if (extractor.check()) {
                    payload.modifier_layer = extractor();
                    return;
                }
            }
            catch (...) {
            }
            throw std::runtime_error(
                "Could not extract SdfLayerHandle from Python object");
        },
        nb::arg("payload"),
        nb::arg("layer"),
        "Set modifier layer on GeomPayload from pxr.Sdf.Layer");

    // Helper functions for setting USD types on GeomPayload
    m.def(
        "set_payload_stage_and_prim",
        [](GeomPayload& payload,
           nb::handle py_stage,
           const std::string& prim_path) {
            pxr::UsdStageRefPtr cpp_stage =
                extract_stage_from_boost_python(py_stage.ptr());
            if (!cpp_stage) {
                throw std::runtime_error("Extracted stage is null");
            }
            payload.stage = cpp_stage;
            payload.prim_path = pxr::SdfPath(prim_path);
            payload.current_time = pxr::UsdTimeCode(0);
        },
        nb::arg("payload"),
        nb::arg("stage"),
        nb::arg("prim_path"),
        "Set stage and prim_path on GeomPayload from pxr.Usd.Stage");

    m.def(
        "set_payload_modifier_paths",
        [](GeomPayload& payload,
           const std::string& output_path,
           const std::string& input_path) {
            payload.modifier_output_path = pxr::SdfPath(output_path);
            payload.modifier_input_path = pxr::SdfPath(input_path);
        },
        nb::arg("payload"),
        nb::arg("output_path"),
        nb::arg("input_path"),
        "Set modifier input/output paths on GeomPayload");

    // Construct a PickEvent (viewport click) and attach it to a GeomPayload.
    // PickEvent isn't bound as a class (it carries USD paths under
    // GEOM_USD_EXTENSION that are awkward to expose), so this factory takes
    // the point+normal as Python tuples. Used by headless tests of pick-driven
    // nodes (e.g. geom_add_point).
    m.def(
        "set_payload_pick_event",
        [](GeomPayload& payload, nb::tuple point, nb::tuple normal) {
            glm::vec3 pt(
                nb::cast<float>(point[0]),
                nb::cast<float>(point[1]),
                nb::cast<float>(point[2]));
            glm::vec3 nrm(
                nb::cast<float>(normal[0]),
                nb::cast<float>(normal[1]),
                nb::cast<float>(normal[2]));
#ifdef GEOM_USD_EXTENSION
            payload.pick = std::make_shared<PickEvent>(
                pt, nrm, pxr::SdfPath(), pxr::SdfPath());
#else
            payload.pick = std::make_shared<PickEvent>(pt, nrm);
#endif
        },
        nb::arg("payload"),
        nb::arg("point"),
        nb::arg("normal"),
        "Attach a viewport pick event (point, normal) to a GeomPayload");

    // Clear the pick event on a GeomPayload (set pick to nullptr). Needed
    // because the nanobind binding of the shared_ptr field doesn't accept
    // Python None directly.
    m.def(
        "clear_payload_pick",
        [](GeomPayload& payload) { payload.pick = nullptr; },
        nb::arg("payload"),
        "Clear the pick event on a GeomPayload");

    // Stage class binding
    nb::class_<Stage>(m, "Stage")
        .def(nb::init<>(), "Create an empty stage")
        .def("graph_cook_count", &Stage::graph_cook_count)
        .def("graph_cook_error", &Stage::graph_cook_error)
        .def(
            "graph_outputs",
            [](Stage& stage, const std::string& path) {
                nb::dict outputs;
                if (auto report = stage.graph_cook_status(pxr::SdfPath(path))) {
                    for (const auto& [port, output] : report->outputs) {
                        nb::dict info;
                        info["type"] = output.type;
                        info["revision"] = output.revision;
                        info["can_export"] = output.can_export;
                        outputs[nb::str(port.c_str())] = info;
                    }
                }
                return outputs;
            })
        .def(
            "export_graph_output",
            [](Stage& stage,
               const std::string& path,
               const std::string& port,
               const std::string& attribute) {
                return stage.export_graph_output(
                    pxr::SdfPath(path), port, attribute);
            },
            nb::arg("path"),
            nb::arg("port"),
            nb::arg("attribute"))
        .def(
            "request_graph_cook",
            [](Stage& stage, const std::string& path) {
                return stage.request_graph_cook(pxr::SdfPath(path));
            })
        .def(
            "graph_cook_nodes",
            [](Stage& stage, const std::string& path) {
                nb::dict nodes;
                if (auto status = stage.graph_cook_status(pxr::SdfPath(path))) {
                    for (const auto& node : status->nodes) {
                        nb::dict state;
                        state["required"] = node.required;
                        state["missing_input"] = node.missing_input;
                        state["primary_error"] = node.id == status->cause;
                        state["error"] = node.error;
                        state["upstream"] = node.upstream;
                        state["port"] = node.port;
                        nodes[nb::int_(node.id)] = state;
                    }
                }
                return nodes;
            })
        .def_rw("save_on_destruct", &Stage::save_on_destruct)
        .def(
            nb::init<const std::string&>(),
            nb::arg("stage_path"),
            "Create stage from USD file path")
        .def(
            "get_usd_stage",
            &Stage::get_usd_stage,
            "Get the underlying UsdStageRefPtr")
        .def(
            "save",
            [](Stage& stage) {
                auto usd_stage = stage.get_usd_stage();
                if (usd_stage) {
                    usd_stage->GetRootLayer()->Save();
                    // Ensure modifier_layer_ is initialized before saving
                    // This handles the case where write_usd node wrote to
                    // session layer directly without going through
                    // Stage::get_modifier_layer()
                    stage.get_modifier_layer();
                    stage.save_modifier_layer();
                    return true;
                }
                return false;
            },
            "Save the stage and modifier layer to file")
        .def(
            "open_stage",
            [](Stage& stage, const std::string& path) {
                return stage.OpenStage(path);
            },
            nb::arg("path"),
            "Open a USD stage and load modifier layer")
        .def(
            "get_modifier_layer_identifier",
            [](Stage& stage) -> std::string {
                auto layer = stage.get_modifier_layer();
                if (layer) {
                    return layer->GetIdentifier();
                }
                return "";
            },
            "Get the modifier layer identifier string for use with "
            "Sdf.Layer.Find()")
        .def(
            "export_to_string",
            [](const Stage& stage) { return stage.stage_content(); },
            "Export stage as USD text")
        .def(
            "get_pxr_stage",
            [](Stage& stage) -> nb::object {
                auto usd_stage = stage.get_usd_stage();
                if (!usd_stage) {
                    throw std::runtime_error("Stage has no USD stage");
                }
                // Convert C++ UsdStageRefPtr to pxr.Usd.Stage (Boost.Python)
                PyObject* pxr_stage = wrap_stage_with_boost_python(usd_stage);
                // Wrap in nanobind object
                return nb::borrow<nb::object>(pxr_stage);
            },
            "Get pxr.Usd.Stage (Boost.Python) object - TRUE INTEROP!")
        .def(
            "traverse_stage",
            [](const Stage& stage, int max_depth) {
                return stage.traverse_stage(max_depth);
            },
            nb::arg("max_depth") = -1,
            "Traverse stage and return prim information for debugging")

        // ---- Simulation driving (headless tick loop) ----
        // Advance the stage by one simulation step: runs the animation system
        // and, for every prim with `Animatable=true`, cooks its modifier node
        // graph once. is_simulating flips after the first tick. See
        // docs/simulation_mechanism.md.
        .def(
            "tick",
            &Stage::tick,
            nb::arg("delta_time"),
            "Advance simulation by one tick (delta_time in seconds).")
        .def(
            "finish_tick",
            &Stage::finish_tick,
            "Finalize a tick (currently a no-op, kept for symmetry with C++).")
        // Time must be kept >= accumulated simulation time, or
        // WithDynamicLogicPrim::should_simulate() short-circuits execution.
        .def(
            "set_render_time",
            [](Stage& stage, float time) {
                stage.set_render_time(pxr::UsdTimeCode(time));
            },
            nb::arg("time"),
            "Set render time (seconds). Must stay ahead of accumulated "
            "simulation time so should_simulate() stays true.")
        .def(
            "get_render_time",
            [](Stage& stage) { return stage.get_render_time().GetValue(); },
            "Get current render time in seconds.")
        .def(
            "should_simulate",
            &Stage::should_simulate,
            "Whether the stage still wants more ticks (render_time >= "
            "current_time).")
        // ---- Asset import ----
        // Translate a .mtlx file's materials into the stage as UsdShade
        // prims under prim_path (root layer — imports are scene content, not
        // modifier overrides). See Stage::import_materialx.
        .def(
            "import_materialx",
            [](Stage& stage,
               const std::string& path,
               const std::string& prim_path) {
                stage.import_materialx(path, pxr::SdfPath(prim_path));
            },
            nb::arg("path"),
            nb::arg("prim_path") = "/MaterialX",
            "Import a .mtlx file's materials as UsdShade prims under "
            "prim_path.")
        // ---- Character control (headless / scripting) ----
        // Inject a movement axis into the stage input state, bypassing the
        // window: x = strafe (D+), y = forward (W+), normalized. Drives the
        // character controllers on subsequent tick() calls.
        .def(
            "set_move_input",
            [](Stage& stage, float x, float y) {
                stage.get_input_state().set_axis_override(x, y);
            },
            nb::arg("x"),
            nb::arg("y"),
            "Set a movement axis override (x=strafe, y=forward) consumed by "
            "character controllers each tick.")
        .def(
            "clear_move_input",
            [](Stage& stage) { stage.get_input_state().clear_axis_override(); },
            "Release the movement axis override (control returns to WASD).")

        // ---- Camera rig / timeline (headless / scripting) ----
        .def(
            "is_playing",
            [](Stage& stage) { return stage.is_playing(); },
            "True while the timeline plays (advanced by tick with the real "
            "elapsed dt).")
        .def(
            "set_playing",
            [](Stage& stage, bool playing) { stage.set_playing(playing); },
            nb::arg("playing"))
        .def("is_auto_key", [](Stage& stage) { return stage.is_auto_key(); })
        .def(
            "set_auto_key",
            [](Stage& stage, bool enabled) { stage.set_auto_key(enabled); },
            nb::arg("enabled"))
        .def(
            "get_scene_cameras",
            [](Stage& stage) {
                std::vector<std::string> out;
                for (auto& p : stage.get_scene_cameras())
                    out.push_back(p.GetString());
                return out;
            },
            "Visible UsdGeomCamera prims, main camera first.")
        .def(
            "get_main_camera",
            [](Stage& stage) { return stage.get_main_camera().GetString(); })
        .def(
            "set_main_camera",
            [](Stage& stage, const std::string& path) {
                stage.set_main_camera(pxr::SdfPath(path));
            },
            nb::arg("path"))
        .def(
            "lock_camera",
            [](Stage& stage, const std::string& path) {
                stage.get_camera_rig().lock_to(pxr::SdfPath(path));
            },
            nb::arg("path"),
            "Lock the view camera to a scene camera (Blender's "
            "camera-to-view): navigation drives it, its keyed animation "
            "drives the view.")
        .def(
            "unlock_camera",
            [](Stage& stage) { stage.get_camera_rig().unlock(); })
        .def(
            "get_locked_camera",
            [](Stage& stage) {
                return stage.get_camera_rig().locked_to().GetString();
            })
        .def(
            "create_camera_from_view",
            [](Stage& stage) {
                return stage.create_camera_from_view().GetString();
            },
            "Create a scene camera at the current view pose, mark it main "
            "and lock the rig to it.")
        .def(
            "camera_rig_position",
            [](Stage& stage) {
                auto p = stage.get_camera_rig().camera()->GetPosition();
                return std::make_tuple(p[0], p[1], p[2]);
            },
            "The view camera's live position (x, y, z) — the lock target "
            "drives it while playing and locked.")
        .def(
            "animation_revision",
            [](Stage& stage) { return stage.animation_revision(); },
            "Monotonic counter bumped on every keyframe write.");

    // USD Stage interoperability functions

    /**
     * THE KEY FUNCTION: Convert pxr.Usd.Stage to GeomPayload
     * This uses Boost.Python to extract the C++ pointer!
     */
    m.def(
        "create_payload_from_pxr_stage",
        [](nb::handle py_stage, const std::string& prim_path = "/geom") {
            // Extract C++ UsdStageRefPtr from pxr.Usd.Stage (Boost.Python
            // object)
            pxr::UsdStageRefPtr cpp_stage =
                extract_stage_from_boost_python(py_stage.ptr());

            if (!cpp_stage) {
                throw std::runtime_error("Extracted stage is null");
            }

            // Create GeomPayload
            GeomPayload payload;
            payload.stage = cpp_stage;
            payload.prim_path = pxr::SdfPath(prim_path);
            payload.current_time = pxr::UsdTimeCode(0);
            payload.delta_time = 0.0f;
            payload.has_simulation = false;
            payload.is_simulating = false;

            return payload;
        },
        nb::arg("pxr_stage"),
        nb::arg("prim_path") = "/geom",
        "Create GeomPayload from pxr.Usd.Stage - TRUE INTEROP! Works with "
        "Boost.Python!");

    /**
     * Convert GeomPayload to pxr.Usd.Stage
     */
    m.def(
        "get_pxr_stage_from_payload",
        [](GeomPayload& payload) -> nb::object {
            if (!payload.stage) {
                throw std::runtime_error("GeomPayload has no stage");
            }
            // Convert C++ UsdStageRefPtr to pxr.Usd.Stage (Boost.Python)
            PyObject* pxr_stage = wrap_stage_with_boost_python(payload.stage);
            // Wrap in nanobind object
            return nb::steal<nb::object>(pxr_stage);
        },
        nb::arg("payload"),
        "Get pxr.Usd.Stage from GeomPayload - TRUE INTEROP!");

    /**
     * Create a GeomPayload from an existing Stage object.
     */
    m.def(
        "create_payload_from_stage",
        [](Stage& stage, const std::string& prim_path = "/geom") {
            GeomPayload payload;
            payload.stage = stage.get_usd_stage();
            payload.prim_path = pxr::SdfPath(prim_path);
            payload.current_time = pxr::UsdTimeCode(0);
            payload.delta_time = 0.0f;
            payload.has_simulation = false;
            payload.is_simulating = false;
            return payload;
        },
        nb::arg("stage"),
        nb::arg("prim_path") = "/geom",
        "Create GeomPayload from Stage object for use with node graph");

    /**
     * Create Stage wrapper from pxr.Usd.Stage
     */
    m.def(
        "create_stage_from_pxr",
        [](nb::handle py_stage) -> Stage* {
            // Extract C++ UsdStageRefPtr
            pxr::UsdStageRefPtr cpp_stage =
                extract_stage_from_boost_python(py_stage.ptr());

            if (!cpp_stage) {
                throw std::runtime_error("Extracted stage is null");
            }

            // Create a new Stage wrapper
            // NOTE: Stage class needs a constructor that accepts UsdStageRefPtr
            // For now, we return nullptr and document the limitation
            throw std::runtime_error(
                "Creating Stage from pxr stage requires Stage class to have "
                "a constructor accepting UsdStageRefPtr. Use "
                "create_payload_from_pxr_stage instead.");
        },
        nb::arg("pxr_stage"),
        "Create Stage from pxr.Usd.Stage (requires Stage class extension)");

    /**
     * CRITICAL: Register GeomPayload type in entt meta system
     * This allows it to be used with NodeSystem::set_global_params_any
     */
    m.def(
        "register_geom_payload_type",
        []() { Ruzino::register_cpp_type<GeomPayload>(); },
        "Register GeomPayload type in entt meta system for node graph usage");

    /**
     * Create meta_any from GeomPayload for use with
     *
     * NodeSystem::set_global_params This is the bridge function that allows

     * * type-erased parameter passing
     */
    m.def(
        "create_meta_any_from_payload",
        [](const GeomPayload& payload) -> entt::meta_any {
            // Ensure type is registered with the correct context
            Ruzino::register_cpp_type<GeomPayload>();

            // Create meta_any with the GeomPayload using the same context
            // CRITICAL: Must use the same entt context as the node system!
            auto& ctx = Ruzino::get_entt_ctx();
            auto type = entt::resolve<GeomPayload>(ctx);

            if (!type) {
                throw std::runtime_error(
                    "GeomPayload type not registered in entt meta system");
            }

            // Create meta_any with explicit context
            return entt::meta_any{ ctx, payload };
        },
        nb::arg("payload"),
        "Create entt::meta_any from GeomPayload for use with "
        "NodeSystem::set_global_params. "
        "This automatically registers the type if not already registered.");

    /**
     * Directly set GeomPayload as global params on a NodeSystem
     *
     * This is a convenience function that handles the meta_any conversion
     * internally
     */
    m.def(
        "set_global_payload",
        [](NodeSystem& system, const GeomPayload& payload) {
            Ruzino::register_cpp_type<GeomPayload>();
            system.set_global_params(payload);
        },
        nb::arg("system"),
        nb::arg("payload"),
        "Set GeomPayload as global parameters on a NodeSystem");

    // --- HosekWilkieSky sun rig (one-way sky -> child light linkage) ---
    m.def(
        "sync_sun_light",
        [](nb::handle py_stage,
           const std::string& sky_path,
           nb::handle py_layer) {
            pxr::UsdStageRefPtr stage =
                extract_stage_from_boost_python(py_stage.ptr());
            pxr::SdfLayerHandle layer;
            if (!py_layer.is_none()) {
                bp::object layer_obj(
                    bp::handle<>(bp::borrowed(py_layer.ptr())));
                bp::extract<pxr::SdfLayerHandle> extractor(layer_obj);
                if (!extractor.check()) {
                    throw std::runtime_error(
                        "layer must be a pxr.Sdf.Layer or None");
                }
                layer = extractor();
            }
            std::string err;
            if (!Ruzino::sync_sun_light(
                    stage, pxr::SdfPath(sky_path), &err, layer)) {
                throw std::runtime_error(err);
            }
        },
        nb::arg("stage"),
        nb::arg("sky_path"),
        nb::arg("layer") = nb::none(),
        "Point the first DistantLight child of a HosekWilkieSky prim along "
        "the sky's world-space sun direction. layer=None authors into the "
        "session (modifier) layer; pass a pxr.Sdf.Layer (e.g. the root "
        "layer of a generated stage) to author there instead. Valid rig "
        "without a sun child is a no-op success.");

    m.def(
        "world_sun_direction",
        [](nb::handle py_stage, const std::string& sky_path) {
            pxr::UsdStageRefPtr stage =
                extract_stage_from_boost_python(py_stage.ptr());
            pxr::GfVec3f dir;
            std::string err;
            if (!Ruzino::world_sun_direction(
                    stage, pxr::SdfPath(sky_path), dir, &err)) {
                throw std::runtime_error(err);
            }
            return nb::make_tuple(dir[0], dir[1], dir[2]);
        },
        nb::arg("stage"),
        nb::arg("sky_path"),
        "World-space TOWARD-sun direction of a HosekWilkieSky prim "
        "(dome-local inputs:sunDirection mapped through its world "
        "transform).");
}
