#pragma once
#include "RHI/ResourceManager/resource_allocator.hpp"
#include "context.hpp"
#include "nvrhi/nvrhi.h"
#include "program_vars.hpp"
#if RUZINO_WITH_OPENUSD
#include "pxr/base/gf/vec2f.h"
#endif

RUZINO_NAMESPACE_OPEN_SCOPE
struct GraphicsRenderState {
    nvrhi::
        static_vector<nvrhi::VertexBufferBinding, nvrhi::c_MaxVertexAttributes>
            vertexBuffers;
    nvrhi::IndexBufferBinding indexBuffer;

    GraphicsRenderState& addVertexBuffer(
        const nvrhi::VertexBufferBinding& value)
    {
        vertexBuffers.push_back(value);
        return *this;
    }
    GraphicsRenderState& setIndexBuffer(const nvrhi::IndexBufferBinding& value)
    {
        indexBuffer = value;
        return *this;
    }
};

class GPUCONTEXT_API GraphicsContext : public GPUContext {
   public:
    explicit GraphicsContext(ResourceAllocator& r, ProgramVars& vars);
    ~GraphicsContext() override;

    GraphicsContext& set_render_target(
        unsigned i,
        const nvrhi::TextureHandle& texture);

    GraphicsContext& set_depth_stencil_target(
        const nvrhi::TextureHandle& texture);

    void draw(
        const GraphicsRenderState& state,
        const ProgramVars& program_vars,
        uint32_t indexCount,
        uint32_t startIndexLocation = 0,
        int32_t baseVertexLocation = 0);

    void draw_instanced(
        const GraphicsRenderState& state,
        const ProgramVars& program_vars,
        uint32_t indexCount,
        uint32_t instanceCount = 1,
        uint32_t startIndexLocation = 0,
        int32_t baseVertexLocation = 0,
        uint32_t startInstanceLocation = 0);

    void draw_indirect(
        const GraphicsRenderState& state,
        const ProgramVars& program_vars,
        nvrhi::IBuffer* indirect_buffer,
        uint32_t draw_count,
        uint32_t offset_bytes = 0);

    // Records a buffer upload on the graphics command list (in order with
    // surrounding draws) — used to bump small per-draw constants between
    // indirect draws without flushing the command list.
    void
    write_buffer(const nvrhi::IBuffer* buffer, const void* data, size_t size);

    void draw_indexed_indirect(
        const GraphicsRenderState& state,
        const ProgramVars& program_vars,
        nvrhi::IBuffer* indirect_buffer,
        uint32_t draw_count);

    GraphicsContext& finish_setting_frame_buffer();
#if RUZINO_WITH_OPENUSD
    GraphicsContext& set_viewport(pxr::GfVec2f size);
#endif
    GraphicsContext& set_viewport(float x, float y);

    GraphicsContext& add_vertex_buffer_desc(
        std::string name,
        uint32_t bufferIndex = 0,
        nvrhi::Format format = nvrhi::Format::UNKNOWN,
        uint32_t elementStride = 0,
        uint32_t arraySize = 1,
        uint32_t offset = 0,
        bool isInstanced = false);

    GraphicsContext& finish_setting_pso();
    void begin() override;

   private:
    nvrhi::GraphicsPipelineDesc pipeline_desc;
    nvrhi::FramebufferDesc framebuffer_desc_;
    nvrhi::FramebufferHandle framebuffer_ = nullptr;

    nvrhi::GraphicsPipelineHandle graphics_pipeline;

    nvrhi::VertexBufferBinding vbufBinding;
    nvrhi::IndexBufferBinding ibufBinding;
    std::vector<nvrhi::VertexAttributeDesc> vertex_attributes_;
    nvrhi::InputLayoutHandle input_layout;
    nvrhi::ShaderHandle vs_shader;
    nvrhi::ShaderHandle ps_shader;
    nvrhi::ViewportState viewport;
};

RUZINO_NAMESPACE_CLOSE_SCOPE