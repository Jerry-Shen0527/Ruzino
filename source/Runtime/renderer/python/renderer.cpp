#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <entt/meta/meta.hpp>

#include "RHI/grid_field_desc.hpp"
#include "RHI/rhi.hpp"
#include "RHI/shared_buffer_registry.hpp"
#include "hd_RUZINO/render_global_payload.hpp"
#include "nodes/core/api.hpp"
#include "nodes/core/node_exec_eager.hpp"
#include "nodes/system/node_system.hpp"
#include "nodes/system/node_system_dl.hpp"
#include "pxr/base/vt/array.h"
#include "pxr/usd/usdGeom/primvarsAPI.h"
#include "pxr/usd/usdVol/volume.h"
#include "spdlog/spdlog.h"
#include "renderParam.h"  // Hd_RUZINO_RenderParam (for reset_accumulation host hook)
#include "renderTLAS.h"

// USD Imaging includes for Hydra rendering
#include "pxr/base/gf/camera.h"
#include "pxr/base/gf/frustum.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/tf/token.h"
#include "pxr/imaging/garch/glApi.h"
#include "pxr/imaging/hd/driver.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/hdx/tokens.h"
#include "pxr/imaging/hgi/hgi.h"
#include "pxr/imaging/hgi/tokens.h"
#include "pxr/usd/usd/editContext.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usdImaging/usdImagingGL/engine.h"
#include "spdlog/spdlog.h"

// windows.h / EGL/egl.h were only needed by the now-removed inline WGL/EGL
// context-creation code; RHI::ensure_gl_driver_loaded owns all of that.

#if RUZINO_WITH_CUDA
#include <cuda_runtime.h>

#include "RHI/internal/cuda_extension.hpp"

#endif

namespace nb = nanobind;
using namespace Ruzino;

namespace {

class RendererRhi {
   public:
    RendererRhi()
    {
        // HgiGL needs a current OpenGL 4.5+ context before it is constructed.
        // The GL context itself has process scope.
        if (!RHI::ensure_gl_driver_loaded()) {
            spdlog::error("Failed to create OpenGL 4.5 context");
        }
        GarchGLApiLoad();
        if (RHI::init(false, true) != 0) {
            RHI::shutdown();
            throw std::runtime_error("Failed to initialize the renderer RHI");
        }
    }

    ~RendererRhi() { RHI::shutdown(); }

    RendererRhi(const RendererRhi&) = delete;
    RendererRhi& operator=(const RendererRhi&) = delete;
};

}  // namespace

// Wrapper class for USD Imaging rendering with node system access
class HydraRenderer {
   public:
    HydraRenderer(const std::string& usd_file, int width, int height)
        : width_(width),
          height_(height)
    {
        // Load USD stage
        stage_ = pxr::UsdStage::Open(usd_file);
        if (!stage_) {
            throw std::runtime_error("Failed to load USD stage: " + usd_file);
        }

        // Create HGI and driver
        hgi_ = pxr::Hgi::CreatePlatformDefaultHgi();
        pxr::HdDriver driver;
        driver.name = pxr::HgiTokens->renderDriver;
        driver.driver = pxr::VtValue(hgi_.get());

        // Create rendering engine
        pxr::UsdImagingGLEngine::Parameters params;
        params.driver = driver;
        params.allowAsynchronousSceneProcessing = false;

        engine_ = std::make_unique<pxr::UsdImagingGLEngine>(params);
        engine_->SetRendererPlugin(pxr::TfToken("Hd_RUZINO_RendererPlugin"));
        engine_->SetRendererSetting(
            pxr::TfToken("RuzinoSynchronousRender"), pxr::VtValue(true));
        engine_->SetEnablePresentation(false);
        engine_->SetRenderBufferSize(pxr::GfVec2i(width, height));
        engine_->SetRenderViewport(pxr::GfVec4d(0, 0, width, height));

        // Pre-create event query for GPU sync in get_output_texture
        event_query_ = RHI::get_device()->createEventQuery();

        // Find camera
        for (const auto& prim : stage_->Traverse()) {
            if (prim.IsA<pxr::UsdGeomCamera>()) {
                camera_ = pxr::UsdGeomCamera(prim);
                break;
            }
        }

        if (!camera_) {
            throw std::runtime_error("No camera found in USD stage");
        }

        // SetFreeCameraMatrices can return before selecting a camera when
        // the authored matrices equal Hydra's defaults (e.g. sky-only USD).
        // Keep a valid scene camera in that case. An explicit matrix change
        // still selects the free camera as before.
        engine_->SetCameraPath(camera_.GetPath());
        sync_camera(pxr::UsdTimeCode::Default());

        // Set AOV
        engine_->SetRendererAov(pxr::HdAovTokens->color);
    }

    // Get the node system from the render delegate (returns raw pointer for
    // Python binding)
    NodeSystem* get_node_system()
    {
        auto value =
            engine_->GetRendererSetting(pxr::TfToken("RenderNodeSystem"));
        if (!value.IsHolding<const void*>()) {
            throw std::runtime_error("Failed to get node system from renderer");
        }

        auto ptr = value.Get<const void*>();
        auto node_system_ptr =
            *static_cast<const std::shared_ptr<NodeSystem>*>(ptr);
        return node_system_ptr
            .get();  // Return raw pointer for cross-module compatibility
    }

    nb::dict get_resource_stats()
    {
        auto* executor = get_node_system()->get_node_tree_executor();
        const auto stats = executor->get_global_payload<RenderGlobalPayload&>()
                               .resource_allocator.stats();
        auto pool = [](const PoolStats& s) {
            nb::dict result;
            result["active"] = s.active;
            result["idle"] = s.idle;
            result["idle_bytes"] = s.idle_bytes;
            result["hits"] = s.hits;
            result["misses"] = s.misses;
            result["evictions"] = s.evictions;
            return result;
        };
        nb::dict bindings;
        bindings["entries"] = stats.bindings.entries;
        bindings["hits"] = stats.bindings.hits;
        bindings["misses"] = stats.bindings.misses;
        bindings["evictions"] = stats.bindings.evictions;
        nb::dict result;
        result["bindings"] = bindings;
        result["textures"] = pool(stats.textures);
        result["buffers"] = pool(stats.buffers);
        result["commands"] = pool(stats.commands);
        return result;
    }

    // Request that the next render() resets the path-tracer accumulation
    // (clears the accumulate node's running average). For interleaved
    // sim+render where each tick() starts a fresh scene, the host calls this
    // between frames so samples don't bleed across sim states. The flag sticks
    // on the render delegate's renderParam until the next render() folds it
    // into global_payload.reset_accumulation and consumes it (see
    // renderer.cpp).
    void reset_accumulation()
    {
        auto rp_value =
            engine_->GetRendererSetting(pxr::TfToken("HdRuzinoRenderParam"));
        if (!rp_value.IsHolding<const void*>()) {
            spdlog::warn(
                "reset_accumulation: renderParam not exposed by delegate");
            return;
        }
        auto* rp = static_cast<Hd_RUZINO_RenderParam*>(
            const_cast<void*>(rp_value.UncheckedGet<const void*>()));
        if (rp)
            rp->pending_force_reset_accumulation = true;
    }

    // Checkpoint a live simulation grid field into USD, so the stage
    // reopens self-contained. Reads the SharedGPUBufferRegistry buffer
    // registered by a producer node (metadata blob = Ruzino::GridFieldDesc,
    // voxel payload = float4 (density, r, g, b)), reads it back to the CPU,
    // and authors the grid metadata + paintField primvars on the
    // UsdVolVolume prim at prim_path (defining the prim when absent). On
    // reopen — without the simulation — GridVolumeImpl falls back to these
    // primvars (its Phase 2 bake path) and renders the checkpointed paint.
    //
    // Returns the voxel count. Throws when the key is not registered or the
    // buffer/metadata doesn't honor the GridFieldDesc contract.
    //
    // When export_path is non-empty, the stage's root layer is exported
    // there after authoring (the primvars live on the root layer, so the
    // export is a standalone checkpoint scene).
    int64_t save_volume_checkpoint(
        const std::string& prim_path,
        const std::string& key = "grid_field/paint",
        const std::string& export_path = "")
    {
        using namespace pxr;

        nvrhi::BufferHandle buf;
        size_t bytes = 0;
        uint64_t version = 0;
        const void* meta_ptr = nullptr;
        size_t meta_bytes = 0;
        if (!Ruzino::SharedGPUBufferRegistry::get().lookup(
                key, buf, bytes, version, &meta_ptr, &meta_bytes) ||
            !buf || meta_bytes < sizeof(Ruzino::GridFieldDesc)) {
            throw std::runtime_error(
                "save_volume_checkpoint: no GridFieldDesc-registered buffer "
                "under key '" +
                key + "'");
        }
        auto* meta = static_cast<const Ruzino::GridFieldDesc*>(meta_ptr);
        if (meta->format != Ruzino::GridFieldFormat::DensityColorRGBA) {
            throw std::runtime_error(
                "save_volume_checkpoint: unsupported grid format " +
                std::to_string(static_cast<uint32_t>(meta->format)));
        }
        const size_t count =
            static_cast<size_t>(meta->resX) * meta->resY * meta->resZ;
        const size_t payload_bytes = count * sizeof(GfVec4f);
        if (count == 0 || bytes < payload_bytes) {
            throw std::runtime_error(
                "save_volume_checkpoint: buffer/vertex-count mismatch "
                "(" +
                std::to_string(bytes) + " bytes for " + std::to_string(count) +
                " voxels)");
        }

        // GPU readback through a staging buffer (same idiom as
        // node_brush_wb_commit.cpp's readback lambda).
        auto device = RHI::get_device();
        auto staging = device->createBuffer(
            nvrhi::BufferDesc{}
                .setByteSize(payload_bytes)
                .setCpuAccess(nvrhi::CpuAccessMode::Read)
                .setDebugName("volume_checkpoint_rb"));
        if (!staging) {
            throw std::runtime_error(
                "save_volume_checkpoint: staging buffer creation failed");
        }
        {
            auto cmd = device->createCommandList();
            cmd->open();
            cmd->copyBuffer(staging, 0, buf, 0, payload_bytes);
            cmd->close();
            device->executeCommandList(cmd);
            device->waitForIdle();
        }
        std::vector<GfVec4f> voxels(count);
        {
            void* mapped =
                device->mapBuffer(staging, nvrhi::CpuAccessMode::Read);
            if (!mapped) {
                throw std::runtime_error(
                    "save_volume_checkpoint: staging map failed");
            }
            memcpy(voxels.data(), mapped, payload_bytes);
            device->unmapBuffer(staging);
        }

        // Author the checkpoint on the ROOT layer — it is scene data (the
        // paint state), not a non-destructive editing override.
        SdfPath path(prim_path);
        {
            UsdEditContext edit_ctx(stage_, stage_->GetRootLayer());
            UsdVolVolume vol(stage_->GetPrimAtPath(path));
            if (!vol) {
                vol = UsdVolVolume::Define(stage_, path);
            }
            UsdGeomPrimvarsAPI pv(vol.GetPrim());
            pv.CreatePrimvar(TfToken("gridResX"), SdfValueTypeNames->Int)
                .Set(static_cast<int>(meta->resX));
            pv.CreatePrimvar(TfToken("gridResY"), SdfValueTypeNames->Int)
                .Set(static_cast<int>(meta->resY));
            pv.CreatePrimvar(TfToken("gridResZ"), SdfValueTypeNames->Int)
                .Set(static_cast<int>(meta->resZ));
            pv.CreatePrimvar(TfToken("cellSizeX"), SdfValueTypeNames->Float)
                .Set(meta->spacingX);
            pv.CreatePrimvar(TfToken("cellSizeY"), SdfValueTypeNames->Float)
                .Set(meta->spacingY);
            pv.CreatePrimvar(TfToken("cellSizeZ"), SdfValueTypeNames->Float)
                .Set(meta->spacingZ);
            pv.CreatePrimvar(TfToken("gridMin"), SdfValueTypeNames->Float3)
                .Set(GfVec3f(meta->originX, meta->originY, meta->originZ));
            VtVec4fArray arr(voxels.begin(), voxels.end());
            pv.CreatePrimvar(
                  TfToken("paintField"), SdfValueTypeNames->Float4Array)
                .Set(arr);
        }

        if (!export_path.empty() &&
            !stage_->GetRootLayer()->Export(export_path)) {
            throw std::runtime_error(
                "save_volume_checkpoint: root layer export to '" + export_path +
                "' failed");
        }

        spdlog::info(
            "save_volume_checkpoint: {} voxels ({}x{}x{}) from '{}' onto {}"
            "{}",
            count,
            meta->resX,
            meta->resY,
            meta->resZ,
            key,
            path.GetString(),
            export_path.empty() ? std::string()
                                : (" -> exported to " + export_path));
        return static_cast<int64_t>(count);
    }

    // Render one frame synchronously (waits for GPU idle). Renders the stage
    // at time 0. See render(double) to render an animation frame at a specific
    // time code.
    void render()
    {
        render(0.0);
    }

    // Render one frame synchronously at a given USD time code. This lets the
    // same in-process HydraRenderer render an animation sequence frame by
    // frame (used by render_gridbox.py for the box-translate sequence) without
    // forking rz_render.exe per frame. The time code selects which authored
    // time sample of the animated primvars (e.g. points) Hydra evaluates.
    void render(double time_code)
    {
        pxr::UsdImagingGLRenderParams params;
        params.enableLighting = true;
        params.enableSceneMaterials = true;
        params.showRender = true;
        params.frame = pxr::UsdTimeCode(time_code);
        sync_camera(params.frame);
        params.drawMode = pxr::UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.colorCorrectionMode = pxr::HdxColorCorrectionTokens->disabled;
        params.clearColor = pxr::GfVec4f(0.2f, 0.2f, 0.2f, 1.0f);

        pxr::UsdPrim root = stage_->GetPseudoRoot();
        engine_->Render(root, params);

        // The render pass has finished submitting this sample. The same
        // thread can now wait for the GPU and collect its command lists.
        RHI::get_device()->waitForIdle();
        RHI::get_device()->runGarbageCollection();
    }

    // Stop the render thread and wait for completion
    void stop()
    {
        engine_->StopRenderer();
    }

    // Get output texture data (legacy CPU copy)
    // name: optional texture name (uses default if empty)
    std::vector<float> get_output_texture(const std::string& name = "")
    {
        // render() publishes the AOV and waits for the GPU before readback.
        pxr::TfToken token_key;

        if (name.empty()) {
            // Legacy: get default texture
            token_key = pxr::TfToken("VulkanColorAov");
        }
        else {
            // New: get named texture
            token_key = pxr::TfToken("VulkanColorAov:" + name);
        }

        auto hacked_handle = engine_->GetRendererSetting(token_key);
        if (!hacked_handle.IsHolding<const void*>()) {
            if (!name.empty()) {
                spdlog::error(
                    "Failed to get texture '{}' - handle not holding void*",
                    name);
                throw std::runtime_error(
                    "Failed to get output texture '" + name + "'");
            }
            throw std::runtime_error("Failed to get output texture");
        }

        // The delegate now returns the ITexture* directly (as void*), so this
        // is a single cast — no double dereference. The old code did
        // `*static_cast<ITexture**>(ptr)` to read through a TextureHandle*,
        // but TextureHandle's overloaded operator&() returned T** pointing at
        // a location whose read occasionally yielded null, crashing here.
        auto texture = static_cast<nvrhi::ITexture*>(
            const_cast<void*>(hacked_handle.Get<const void*>()));

        if (!texture) {
            spdlog::error(
                "get_output_texture: the '{}' handle is present in the render "
                "delegate's presented_textures map but holds a null texture "
                "pointer (the AOV texture was likely released before read). "
                "Ensure render() completed and the AOV was not finalized.",
                name.empty() ? std::string("default") : name);
            throw std::runtime_error(
                "Output texture handle is null — render may have finalized "
                "the AOV before it was read");
        }

        // Create staging texture and copy
        nvrhi::TextureDesc staging_desc;
        staging_desc.width = width_;
        staging_desc.height = height_;
        staging_desc.format = texture->getDesc().format;
        staging_desc.initialState = nvrhi::ResourceStates::CopyDest;

        auto staging_texture = RHI::get_device()->createStagingTexture(
            staging_desc, nvrhi::CpuAccessMode::Read);

        // Flush all pending GPU work before copying (ensures render commands
        // complete)
        RHI::get_device()->waitForIdle();

        auto cmd_list = RHI::get_device()->createCommandList();
        cmd_list->open();
        cmd_list->copyTexture(staging_texture, {}, texture, {});
        cmd_list->close();
        RHI::get_device()->executeCommandList(cmd_list.Get());

        RHI::get_device()->setEventQuery(
            event_query_.Get(), nvrhi::CommandQueue::Graphics);
        RHI::get_device()->waitEventQuery(event_query_.Get());

        // Read data
        size_t pitch;
        auto mapped = RHI::get_device()->mapStagingTexture(
            staging_texture, {}, nvrhi::CpuAccessMode::Read, &pitch);

        std::vector<float> result(width_ * height_ * 4);
        size_t row_size = width_ * 4 * sizeof(float);

        if (pitch == row_size) {
            memcpy(result.data(), mapped, height_ * row_size);
        }
        else {
            auto src_ptr = static_cast<uint8_t*>(mapped);
            auto dst_ptr = reinterpret_cast<uint8_t*>(result.data());
            for (int i = 0; i < height_; ++i) {
                memcpy(dst_ptr, src_ptr, row_size);
                src_ptr += pitch;
                dst_ptr += row_size;
            }
        }

        RHI::get_device()->unmapStagingTexture(staging_texture);
        return result;
    }

#if RUZINO_WITH_CUDA
    // Get output texture as CUDA buffer (zero-copy to GPU)
    // name: optional texture name (uses default if empty)
    Ruzino::cuda::CUDALinearBufferHandle get_output_cuda_buffer(
        const std::string& name = "")
    {
        pxr::TfToken token_key;

        if (name.empty()) {
            // Legacy: get default texture
            token_key = pxr::TfToken("VulkanColorAov");
        }
        else {
            // New: get named texture
            token_key = pxr::TfToken("VulkanColorAov:" + name);
        }

        auto hacked_handle = engine_->GetRendererSetting(token_key);
        if (!hacked_handle.IsHolding<const void*>()) {
            if (!name.empty()) {
                throw std::runtime_error(
                    "Failed to get output texture '" + name + "'");
            }
            throw std::runtime_error("Failed to get output texture");
        }

        // Single cast: delegate returns ITexture* directly (see
        // get_output_texture for why the old double-deref was unsafe).
        auto texture = static_cast<nvrhi::ITexture*>(
            const_cast<void*>(hacked_handle.Get<const void*>()));

        // Determine element size based on format
        uint32_t element_size = 0;
        const auto& desc = texture->getDesc();
        switch (desc.format) {
            case nvrhi::Format::RGBA32_FLOAT: element_size = 16; break;
            case nvrhi::Format::RGB32_FLOAT: element_size = 12; break;
            case nvrhi::Format::RG32_FLOAT: element_size = 8; break;
            case nvrhi::Format::R32_FLOAT: element_size = 4; break;
            default:
                element_size = 16;  // Default to RGBA32
                break;
        }

        // Use existing CUDA texture conversion
        return Ruzino::cuda::copy_texture_to_linear_buffer_with_cleanup(
            RHI::get_device(), texture, element_size);
    }
#endif

    int width() const
    {
        return width_;
    }
    int height() const
    {
        return height_;
    }

   private:
    // SetCameraState creates a free camera in the imaging engine. It does
    // not follow our USD camera when Render advances the stage time.
    void sync_camera(pxr::UsdTimeCode time)
    {
        if (!camera_)
            return;
        auto frustum = camera_.GetCamera(time).GetFrustum();
        auto view = frustum.ComputeViewMatrix();
        auto projection = frustum.ComputeProjectionMatrix();
        if (view != view_ || projection != projection_) {
            engine_->SetCameraState(view, projection);
            view_ = view;
            projection_ = projection;
        }
    }

    pxr::GfMatrix4d view_{ 0.0 };
    pxr::GfMatrix4d projection_{ 0.0 };

    // Release the event query, engine, and Hgi before dropping the device
    // reference, including when construction fails partway through.
    RendererRhi rhi_;
    pxr::UsdStageRefPtr stage_;
    pxr::UsdGeomCamera camera_;
    std::unique_ptr<pxr::Hgi> hgi_;
    std::unique_ptr<pxr::UsdImagingGLEngine> engine_;
    nvrhi::EventQueryHandle event_query_;
    int width_;
    int height_;
};

NB_MODULE(hd_RUZINO_py, m)
{
    m.doc() =
        "Ruzino Renderer Python bindings - Render graph support with USD/Hydra";

    // Import NodeSystem type from nodes_system_py module for cross-module
    // compatibility
    nb::module_::import_("nodes_system_py");

    // HydraRenderer class - provides USD + Hydra + Node System integration
    nb::class_<HydraRenderer>(m, "HydraRenderer")
        .def(
            nb::init<const char*, int, int>(),
            nb::arg("usd_file"),
            nb::arg("width") = 1920,
            nb::arg("height") = 1080,
            "Create a Hydra renderer for a USD stage")
        .def(
            "get_node_system",
            &HydraRenderer::get_node_system,
            nb::rv_policy::reference,
            "Get the NodeSystem from the Hydra render delegate")
        .def(
            "get_resource_stats",
            &HydraRenderer::get_resource_stats,
            "Snapshot of render graph pool occupancy and cache counters")
        .def(
            "render",
            static_cast<void (HydraRenderer::*)()>(&HydraRenderer::render),
            "Render one frame at time 0")
        .def(
            "render",
            static_cast<void (HydraRenderer::*)(double)>(
                &HydraRenderer::render),
            nb::arg("time_code"),
            "Render one frame at a given USD time code (for animation)")
        .def(
            "stop",
            &HydraRenderer::stop,
            "Stop the render thread and wait for completion")
        .def(
            "reset_accumulation",
            &HydraRenderer::reset_accumulation,
            "Force the next render() to clear the accumulate node's running "
            "average. Call between sim frames in interleaved sim+render so "
            "path-tracer samples don't bleed across sim states.")
        .def(
            "save_volume_checkpoint",
            &HydraRenderer::save_volume_checkpoint,
            nb::arg("prim_path"),
            nb::arg("key") = "grid_field/paint",
            nb::arg("export_path") = "",
            "Checkpoint the live grid-field registry buffer (key) into USD "
            "primvars on the UsdVolVolume prim at prim_path (grid res / "
            "per-axis spacing / origin / paintField Float4[]). Returns the "
            "voxel count. On reopen without the simulation, the grid volume "
            "rprim renders from these primvars (bake fallback path). "
            "export_path: also write the stage's root layer to this file.")
        .def(
            "get_output_texture",
            [](HydraRenderer& self) -> std::vector<float> {
                return self.get_output_texture();
            },
            "Get the rendered texture as a float array (RGBA, row-major).")
        .def(
            "get_output_texture",
            [](HydraRenderer& self, const std::string& name)
                -> std::vector<float> { return self.get_output_texture(name); },
            nb::arg("name"),
            "Get a named texture from present nodes as a float array.")
#if RUZINO_WITH_CUDA
        .def(
            "get_output_cuda_buffer",
            [](HydraRenderer& self) -> Ruzino::cuda::CUDALinearBufferHandle {
                return self.get_output_cuda_buffer();
            },
            "Get the rendered texture as CUDA buffer (GPU memory, zero-copy).")
        .def(
            "get_output_cuda_buffer",
            [](HydraRenderer& self, const std::string& name)
                -> Ruzino::cuda::CUDALinearBufferHandle {
                return self.get_output_cuda_buffer(name);
            },
            nb::arg("name"),
            "Get a named texture from present nodes as CUDA buffer.")
#endif
        .def_prop_ro("width", &HydraRenderer::width)
        .def_prop_ro("height", &HydraRenderer::height);

    // Helper function to create render system (just returns NodeSystem)
    m.def(
        "create_render_system",
        []() { return create_dynamic_loading_system(); },
        "Create a new render node system");

    // Helper to create render executor (just returns standard
    // EagerNodeTreeExecutor) The render-specific logic is in the C++ nodes
    // themselves
    m.def(
        "create_render_executor",
        []() { return std::make_shared<EagerNodeTreeExecutor>(); },
        "Create a new node tree executor");

    // Create a basic RenderGlobalPayload wrapped in meta_any for standalone
    // Python rendering This is a minimal version without USD integration,
    // suitable for testing
    m.def(
        "create_render_global_payload",
        []() -> entt::meta_any {
            // Create empty arrays for cameras, lights, and materials (use
            // static to keep them alive)
            nvrhi::IDevice* device = RHI::get_device();

            static VtArray<Hd_RUZINO_Camera*> cameras;
            static VtArray<Hd_RUZINO_Light*> lights;
            static TfHashMap<SdfPath, Hd_RUZINO_Material*, TfHash> materials;
            static std::unique_ptr<Hd_RUZINO_RenderInstanceCollection>
                instance_collection;

            //// Initialize on first call
            // if (!instance_collection) {
            //     instance_collection =
            //         std::make_unique<Hd_RUZINO_RenderInstanceCollection>();
            // }

            //// Create the payload
            // RenderGlobalPayload payload(&cameras, &lights, &materials,
            // device); payload.InstanceCollection = instance_collection.get();
            // payload.InstanceCollection = nullptr;
            // payload.lens_system = nullptr;  // Not needed for basic rendering

            //// Register type and wrap in meta_any
            // Ruzino::register_cpp_type<RenderGlobalPayload>();
            auto& ctx = Ruzino::get_entt_ctx();
            return entt::meta_any{ ctx, 1 };
        },
        "Create a basic RenderGlobalPayload wrapped in meta_any for standalone "
        "rendering");
    //
    //    // Helper to wrap RenderGlobalPayload in meta_any for node system
    //    (kept for
    //    // compatibility)
    //    m.def(
    //        "create_meta_any_from_render_payload",
    //        [](const RenderGlobalPayload& payload) -> entt::meta_any {
    //            // Ensure type is registered with the correct context
    //            Ruzino::register_cpp_type<RenderGlobalPayload>();
    //
    //            // Create meta_any with the RenderGlobalPayload using the same
    //            // context CRITICAL: Must use the same entt context as the
    //            node
    //            // system!
    //            auto& ctx = Ruzino::get_entt_ctx();
    //            auto type = entt::resolve<RenderGlobalPayload>(ctx);
    //
    //            if (!type) {
    //                throw std::runtime_error(
    //                    "RenderGlobalPayload type not registered in entt meta
    //                    " "system");
    //            }
    //
    //            // Create meta_any with explicit context
    //            return entt::meta_any{ ctx, payload };
    //        },
    //        nb::arg("payload"),
    //        "Wrap RenderGlobalPayload in meta_any for node system use");
}
