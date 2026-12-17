/*
 * Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/*
License for Dear ImGui

Copyright (c) 2014-2019 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

#include "imgui_nvrhi.h"

#include <imgui.h>
#include <nvrhi/nvrhi.h>
#include <spdlog/spdlog.h>
#include <stddef.h>

#include <cstring>

#include "RHI/ShaderFactory/shader.hpp"

const char* vertex_shader_source = R"(
struct Constants {
    float2 invDisplaySize;
};

#ifdef SPIRV

[[vk::push_constant]] ConstantBuffer<Constants> g_Const;

#else

cbuffer g_Const : register(b0)
{
    Constants g_Const;
}

#endif

struct VS_INPUT {
    float2 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 col : COLOR0;
};

struct PS_INPUT {
    float4 out_pos : SV_POSITION;
    float4 out_col : COLOR0;
    float2 out_uv : TEXCOORD0;
};

PS_INPUT main(VS_INPUT input)
{
    PS_INPUT output;
    output.out_pos.xy =
        input.pos.xy * g_Const.invDisplaySize * float2(2.0, -2.0) +
        float2(-1.0, 1.0);
    output.out_pos.zw = float2(0, 1);
    output.out_col = input.col;
    output.out_uv = input.uv;
    return output;
}
)";

const char* pixel_shader_source = R"(
struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float2 uv  : TEXCOORD0;
};

Texture2D<float4> texture0 : register(t0);
SamplerState sampler0 : register(s0);

float4 main(PS_INPUT input) : SV_Target
{
    float4 sampledColor = texture0.Sample(sampler0, input.uv);
    float4 out_col = input.col * sampledColor;
    return out_col;
}
)";

RUZINO_NAMESPACE_OPEN_SCOPE

struct VERTEX_CONSTANT_BUFFER {
    float mvp[4][4];
};

bool ImGui_NVRHI::createFontSampler()
{
    const auto desc = nvrhi::SamplerDesc()
                          .setAllAddressModes(nvrhi::SamplerAddressMode::Wrap)
                          .setAllFilters(true);

    fontSampler = renderer->createSampler(desc);
    return fontSampler != nullptr;
}

// Expand ImGui's texture data to RGBA32 (white RGB, coverage in alpha) so the
// pixel shader keeps sampling .rgba unchanged, whether ImGui requested an
// Alpha8 atlas (the default with RendererHasTextures) or an RGBA32 one.
void ImGui_NVRHI::UploadTexturePixels(
    nvrhi::ICommandList* commandList,
    const ImTextureData* tex,
    const nvrhi::TextureHandle& texture)
{
    const size_t pixel_count = size_t(tex->Width) * size_t(tex->Height);
    scratch_rgba_.resize(pixel_count);
    if (tex->Format == ImTextureFormat_Alpha8) {
        const uint8_t* src = tex->Pixels;
        for (size_t i = 0; i < pixel_count; ++i) {
            scratch_rgba_[i] = 0x00FFFFFFu | (uint32_t(src[i]) << 24);
        }
    }
    else {
        memcpy(
            scratch_rgba_.data(), tex->Pixels, pixel_count * sizeof(uint32_t));
    }
    commandList->writeTexture(
        texture, 0, 0, scratch_rgba_.data(), tex->Width * sizeof(uint32_t));
}

// Dear ImGui 1.92 dynamic-texture path: glyphs are rasterized on demand
// (full CJK coverage etc.) and show up as create/update/destroy requests on
// the platform texture list. Atlas updates are rare, so every change
// recreates the GPU texture — no partial-update barrier handling needed.
void ImGui_NVRHI::ProcessTextureRequests()
{
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    for (ImTextureData* tex : platform_io.Textures) {
        if (tex->Status == ImTextureStatus_WantCreate ||
            tex->Status == ImTextureStatus_WantUpdates) {
            nvrhi::TextureDesc desc;
            desc.width = tex->Width;
            desc.height = tex->Height;
            desc.format = nvrhi::Format::RGBA8_UNORM;
            desc.debugName = "ImGui texture";
            nvrhi::TextureHandle texture = renderer->createTexture(desc);
            if (!texture) {
                spdlog::error(
                    "ImGui_NVRHI: failed to create {}x{} texture",
                    tex->Width,
                    tex->Height);
                continue;
            }

            m_commandList->beginTrackingTextureState(
                texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common);
            UploadTexturePixels(m_commandList, tex, texture);
            m_commandList->setPermanentTextureState(
                texture, nvrhi::ResourceStates::ShaderResource);
            m_commandList->commitBarriers();

            textures_[tex] = texture;
            tex->SetTexID(reinterpret_cast<ImTextureID>(texture.Get()));
            tex->SetStatus(ImTextureStatus_OK);
        }
        else if (tex->Status == ImTextureStatus_WantDestroy) {
            if (auto it = textures_.find(tex); it != textures_.end()) {
                bindings_.invalidate(it->second.Get());
                textures_.erase(it);
            }
            // ImGui 1.92 contract: a backend that sets Destroyed must also
            // clear TexID and BackendUserData, or ImFontAtlasUpdateNewFrame
            // asserts on the next atlas rebuild (the dynamic-font path
            // rebuilds whenever glyph sets grow).
            tex->SetTexID(ImTextureID_Invalid);
            tex->BackendUserData = nullptr;
            tex->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

bool ImGui_NVRHI::init(
    nvrhi::DeviceHandle renderer,
    std::shared_ptr<ShaderFactory> shaderFactory)
{
    this->renderer = renderer;


    m_commandList = renderer->createCommandList();

    m_commandList->open();

    std::string error_string;

    ShaderReflectionInfo binding_layout;

    vertexShader = shaderFactory->compile_shader(
        "main",
        nvrhi::ShaderType::Vertex,
        {},
        binding_layout,
        error_string,
        { { "SPIRV", "0" } },
        std::string(vertex_shader_source));

    pixelShader = shaderFactory->compile_shader(
        "main",
        nvrhi::ShaderType::Pixel,
        {},
        binding_layout,
        error_string,
        { { "SPIRV", "0" } },
        std::string(pixel_shader_source));

    if (!vertexShader || !pixelShader) {
        spdlog::error("Failed to create an ImGUI shader: {}", error_string);
        return false;
    }

    // create attribute layout object
    nvrhi::VertexAttributeDesc vertexAttribLayout[] = {
        { "POSITION",
          nvrhi::Format::RG32_FLOAT,
          1,
          0,
          offsetof(ImDrawVert, pos),
          sizeof(ImDrawVert),
          false },
        { "TEXCOORD",
          nvrhi::Format::RG32_FLOAT,
          1,
          0,
          offsetof(ImDrawVert, uv),
          sizeof(ImDrawVert),
          false },
        { "COLOR",
          nvrhi::Format::RGBA8_UNORM,
          1,
          0,
          offsetof(ImDrawVert, col),
          sizeof(ImDrawVert),
          false },
    };

    shaderAttribLayout = renderer->createInputLayout(
        vertexAttribLayout,
        sizeof(vertexAttribLayout) / sizeof(vertexAttribLayout[0]));

    // Declare dynamic-texture support (see ProcessTextureRequests): ImGui
    // rasterizes glyphs on demand — any script, no glyph-range limits — and
    // no atlas needs to be built here. The host may still have added its own
    // fonts before Init(); only fall back to the built-in bitmap font when
    // the atlas is still empty.
    auto& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    if (io.Fonts->Fonts.empty()) {
        io.Fonts->AddFontDefault();
    }

    if (!createFontSampler()) {
        return false;
    }

    // create PSO
    {
        nvrhi::BlendState blendState;
        blendState.targets[0]
            .setBlendEnable(true)
            .setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
            .setDestBlend(nvrhi::BlendFactor::InvSrcAlpha)
            .setSrcBlendAlpha(nvrhi::BlendFactor::InvSrcAlpha)
            .setDestBlendAlpha(nvrhi::BlendFactor::Zero);

        auto rasterState = nvrhi::RasterState()
                               .setFillSolid()
                               .setCullNone()
                               .setScissorEnable(true)
                               .setDepthClipEnable(true);

        auto depthStencilState =
            nvrhi::DepthStencilState()
                .disableDepthTest()
                .enableDepthWrite()
                .disableStencil()
                .setDepthFunc(nvrhi::ComparisonFunc::Always);

        nvrhi::RenderState renderState;
        renderState.blendState = blendState;
        renderState.depthStencilState = depthStencilState;
        renderState.rasterState = rasterState;

        nvrhi::BindingLayoutDesc layoutDesc;
        layoutDesc.visibility = nvrhi::ShaderType::All;
        layoutDesc.bindings = { nvrhi::BindingLayoutItem::PushConstants(
                                    0, sizeof(float) * 2),
                                nvrhi::BindingLayoutItem::Texture_SRV(0),
                                nvrhi::BindingLayoutItem::Sampler(0) };
        bindingLayout = renderer->createBindingLayout(layoutDesc);

        basePSODesc.primType = nvrhi::PrimitiveType::TriangleList;
        basePSODesc.inputLayout = shaderAttribLayout;
        basePSODesc.VS = vertexShader;
        basePSODesc.PS = pixelShader;
        basePSODesc.renderState = renderState;
        basePSODesc.bindingLayouts = { bindingLayout };
    }

    m_commandList->close();
    renderer->executeCommandList(m_commandList);

    return true;
}

bool ImGui_NVRHI::reallocateBuffer(
    nvrhi::BufferHandle& buffer,
    size_t requiredSize,
    size_t reallocateSize,
    const bool indexBuffer)
{
    if (buffer == nullptr ||
        size_t(buffer->getDesc().byteSize) < requiredSize) {
        nvrhi::BufferDesc desc;
        desc.byteSize = uint32_t(reallocateSize);
        desc.structStride = 0;
        desc.debugName =
            indexBuffer ? "ImGui index buffer" : "ImGui vertex buffer";
        desc.canHaveUAVs = false;
        desc.isVertexBuffer = !indexBuffer;
        desc.isIndexBuffer = indexBuffer;
        desc.isDrawIndirectArgs = false;
        desc.isVolatile = false;
        desc.initialState = indexBuffer ? nvrhi::ResourceStates::IndexBuffer
                                        : nvrhi::ResourceStates::VertexBuffer;
        desc.keepInitialState = true;

        buffer = renderer->createBuffer(desc);

        if (!buffer) {
            return false;
        }
    }

    return true;
}

bool ImGui_NVRHI::beginFrame(float elapsedTimeSeconds)
{
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = elapsedTimeSeconds;
    io.MouseDrawCursor = false;

    ImGui::NewFrame();

    return true;
}

nvrhi::IGraphicsPipeline* ImGui_NVRHI::getPSO(nvrhi::IFramebuffer* fb)
{
    if (pso)
        return pso;

    pso = renderer->createGraphicsPipeline(basePSODesc, fb);
    assert(pso);

    return pso;
}

nvrhi::BindingSetHandle ImGui_NVRHI::getBindingSet(nvrhi::ITexture* texture)
{
    nvrhi::BindingSetDesc desc;

    desc.bindings = { nvrhi::BindingSetItem::PushConstants(
                          0, sizeof(float) * 2),
                      nvrhi::BindingSetItem::Texture_SRV(0, texture),
                      nvrhi::BindingSetItem::Sampler(0, fontSampler) };

    auto binding = bindings_.get(renderer, desc, bindingLayout);
    assert(binding);

    return binding;
}

bool ImGui_NVRHI::updateGeometry(nvrhi::ICommandList* commandList)
{
    ImDrawData* drawData = ImGui::GetDrawData();

    // create/resize vertex and index buffers if needed
    if (!reallocateBuffer(
            vertexBuffer,
            drawData->TotalVtxCount * sizeof(ImDrawVert),
            (drawData->TotalVtxCount + 5000) * sizeof(ImDrawVert),
            false)) {
        return false;
    }

    if (!reallocateBuffer(
            indexBuffer,
            drawData->TotalIdxCount * sizeof(ImDrawIdx),
            (drawData->TotalIdxCount + 5000) * sizeof(ImDrawIdx),
            true)) {
        return false;
    }

    vtxBuffer.resize(vertexBuffer->getDesc().byteSize / sizeof(ImDrawVert));
    idxBuffer.resize(indexBuffer->getDesc().byteSize / sizeof(ImDrawIdx));

    // copy and convert all vertices into a single contiguous buffer
    ImDrawVert* vtxDst = &vtxBuffer[0];
    ImDrawIdx* idxDst = &idxBuffer[0];

    for (int n = 0; n < drawData->CmdListsCount; n++) {
        const ImDrawList* cmdList = drawData->CmdLists[n];

        memcpy(
            vtxDst,
            cmdList->VtxBuffer.Data,
            cmdList->VtxBuffer.Size * sizeof(ImDrawVert));
        memcpy(
            idxDst,
            cmdList->IdxBuffer.Data,
            cmdList->IdxBuffer.Size * sizeof(ImDrawIdx));

        vtxDst += cmdList->VtxBuffer.Size;
        idxDst += cmdList->IdxBuffer.Size;
    }

    commandList->writeBuffer(
        vertexBuffer, &vtxBuffer[0], vertexBuffer->getDesc().byteSize);
    commandList->writeBuffer(
        indexBuffer, &idxBuffer[0], indexBuffer->getDesc().byteSize);

    return true;
}

bool ImGui_NVRHI::render(nvrhi::IFramebuffer* framebuffer)
{
    ImDrawData* drawData = ImGui::GetDrawData();
    const auto& io = ImGui::GetIO();

    m_commandList->open();
    m_commandList->beginMarker("ImGUI");

    bindings_.gc();
    // Honor texture create/update/destroy requests (font atlas growth)
    // before any draw command references them.
    ProcessTextureRequests();

    m_commandList->clearTextureFloat(
        framebuffer->getDesc().colorAttachments[0].texture,
        {},
        nvrhi::Color{ 0.0f, 0.0f, 0.0f, 1.0f });

    if (!updateGeometry(m_commandList)) {
        return false;
    }

    // handle DPI scaling
    drawData->ScaleClipRects(io.DisplayFramebufferScale);

    float invDisplaySize[2] = { 1.f / io.DisplaySize.x,
                                1.f / io.DisplaySize.y };

    // set up graphics state
    nvrhi::GraphicsState drawState;

    drawState.framebuffer = framebuffer;
    assert(drawState.framebuffer);

    drawState.pipeline = getPSO(drawState.framebuffer);

    drawState.viewport.viewports.push_back(
        nvrhi::Viewport(
            io.DisplaySize.x * io.DisplayFramebufferScale.x,
            io.DisplaySize.y * io.DisplayFramebufferScale.y));
    drawState.viewport.scissorRects.resize(1);  // updated below

    nvrhi::VertexBufferBinding vbufBinding;
    vbufBinding.buffer = vertexBuffer;
    vbufBinding.slot = 0;
    vbufBinding.offset = 0;
    drawState.vertexBuffers.push_back(vbufBinding);

    drawState.indexBuffer.buffer = indexBuffer;
    drawState.indexBuffer.format =
        (sizeof(ImDrawIdx) == 2 ? nvrhi::Format::R16_UINT
                                : nvrhi::Format::R32_UINT);
    drawState.indexBuffer.offset = 0;

    // render command lists
    int vtxOffset = 0;
    int idxOffset = 0;
    for (int n = 0; n < drawData->CmdListsCount; n++) {
        const ImDrawList* cmdList = drawData->CmdLists[n];
        for (int i = 0; i < cmdList->CmdBuffer.Size; i++) {
            const ImDrawCmd* pCmd = &cmdList->CmdBuffer[i];

            if (pCmd->UserCallback) {
                pCmd->UserCallback(cmdList, pCmd);
            }
            else {
                auto bindingSet = getBindingSet(
                    reinterpret_cast<nvrhi::ITexture*>(pCmd->GetTexID()));
                drawState.bindings = { bindingSet };
                assert(drawState.bindings[0]);

                drawState.viewport.scissorRects[0] = nvrhi::Rect(
                    int(pCmd->ClipRect.x),
                    std::max(int(pCmd->ClipRect.z), int(pCmd->ClipRect.x) + 1),
                    int(pCmd->ClipRect.y),
                    std::max(int(pCmd->ClipRect.w), int(pCmd->ClipRect.y) + 1));

                nvrhi::DrawArguments drawArguments;
                drawArguments.vertexCount = pCmd->ElemCount;
                drawArguments.startIndexLocation = idxOffset;
                drawArguments.startVertexLocation = vtxOffset;

                m_commandList->setGraphicsState(drawState);
                m_commandList->setPushConstants(
                    invDisplaySize, sizeof(invDisplaySize));
                m_commandList->drawIndexed(drawArguments);

            }

            idxOffset += pCmd->ElemCount;
        }

        vtxOffset += cmdList->VtxBuffer.Size;
    }

    m_commandList->endMarker();
    m_commandList->close();
    renderer->executeCommandList(m_commandList);

    return true;
}

void ImGui_NVRHI::backbufferResizing()
{
    pso = nullptr;
}
RUZINO_NAMESPACE_CLOSE_SCOPE
