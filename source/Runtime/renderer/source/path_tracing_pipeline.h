#pragma once

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "GPUContext/raytracing_context.hpp"
#include "api.h"
#include "pxr/usd/sdf/path.h"

RUZINO_NAMESPACE_OPEN_SCOPE

class Hd_RUZINO_RenderInstanceCollection;
struct RenderGlobalPayload;

struct PathTracingCompileFailure {
    ProgramHandle program;
    uint32_t shader_version;
    bool sampled_spectrum;
    std::string dome_shader;
    std::chrono::steady_clock::time_point next_check;
    std::chrono::steady_clock::time_point retry;
};

std::string HD_RUZINO_API path_tracing_dome_shader(
    const RenderGlobalPayload& scene);

class HD_RUZINO_API PathTracingPipeline {
   public:
    static const PathTracingCompileFailure* compile_failure(
        Hd_RUZINO_RenderInstanceCollection& instances,
        bool sampled_spectrum,
        const std::string& dome_shader);

    PathTracingPipeline(
        RenderGlobalPayload& scene,
        Hd_RUZINO_RenderInstanceCollection& instances,
        bool sampled_spectrum,
        std::string dome_shader,
        bool background);
    ~PathTracingPipeline();

    bool matches(
        const RenderGlobalPayload& scene,
        bool sampled_spectrum,
        const std::string& dome_shader) const;
    void finish_preparing();

    bool select_dome_shader(const std::string& path);
    uint32_t fetch_base() const;
    uint32_t dome_slot() const;
    uint32_t material_count() const;
    bool has_dome_shader() const;
    bool shader_updated() const;

    ProgramVars& variables() { return *vars_; }
    RaytracingContext& context() { return *context_; }

   private:
    using MaterialKey = std::tuple<pxr::SdfPath, unsigned, uint32_t>;
    static std::vector<MaterialKey> material_key(
        const RenderGlobalPayload& scene);
    void build_program(
        RenderGlobalPayload& scene,
        Hd_RUZINO_RenderInstanceCollection& instances);
    void announce_shaders();

    ResourceAllocator& allocator_;
    bool use_sampled_spectrum_;
    std::string dome_shader_path_;
    std::vector<std::string> dome_shaders_;
    uint32_t selected_dome_ = 0;
    std::vector<MaterialKey> material_key_;
    // Eval code belongs to a shader. Fetch and opacity records belong to a
    // material header slot, including holes left by deleted materials.
    std::vector<std::string> custom_evaluators_;
    std::vector<std::string> fetch_names_;
    ProgramHandle program_;
    std::unique_ptr<ProgramVars> vars_;
    std::unique_ptr<RaytracingContext> context_;
    std::future<nvrhi::rt::PipelineHandle> pending_;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
