//
// Copyright 2020 Pixar
//
// Licensed under the Apache License, Version 2.0 (the "Apache License")
// with the following modification; you may not use this file except in
// compliance with the Apache License and the following modification to it:
// Section 6. Trademarks. is deleted and replaced with:
//
// 6. Trademarks. This License does not grant permission to use the trade
//    names, trademarks, service marks, or product names of the Licensor
//    and its affiliates, except as required to comply with Section 4(c) of
//    the License and to reproduce the content of the NOTICE file.
//
// You may obtain a copy of the Apache License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the Apache License with the above modification is
// distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
// KIND, either express or implied. See the Apache License for the specific
// language governing permissions and limitations under the Apache License.
//
#include "renderPass.h"
#include "RHI/interaction_trace.hpp"

#include <iostream>

#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/imaging/hd/renderPass.h"
#include "pxr/imaging/hd/renderPassState.h"
#include "renderBuffer.h"

RUZINO_NAMESPACE_OPEN_SCOPE
using namespace pxr;
Hd_RUZINO_RenderPass::Hd_RUZINO_RenderPass(
    HdRenderIndex* index,
    const HdRprimCollection& collection,
    HdRenderThread* renderThread,
    Hd_RUZINO_Renderer* renderer,
    std::atomic<int>* sceneVersion)
    : HdRenderPass(index, collection),
      _renderThread(renderThread),
      _renderer(renderer),
      _sceneVersion(sceneVersion),
      _lastSceneVersion(0),
      _lastSettingsVersion(0)
{
}

Hd_RUZINO_RenderPass::~Hd_RUZINO_RenderPass()
{
    std::cout << "Destroying renderPass" << std::endl;
}

void Hd_RUZINO_RenderPass::_Sync()
{
    ui_trace::Scope sync("hydra.prewarm");
    _renderer->PrewarmPathTracing();
}

static GfRect2i _GetDataWindow(
    const HdRenderPassStateSharedPtr& renderPassState)
{
    const CameraUtilFraming& framing = renderPassState->GetFraming();
    if (framing.IsValid()) {
        return framing.dataWindow;
    }
    else {
        const GfVec4f vp = renderPassState->GetViewport();
        return GfRect2i(GfVec2i(0), int(vp[2]), int(vp[3]));
    }
}

void Hd_RUZINO_RenderPass::_Execute(
    const HdRenderPassStateSharedPtr& renderPassState,
    const TfTokenVector& renderTags)
{
    ui_trace::Scope pass_time("hydra.pass");
    int currentSceneVersion = _sceneVersion->load();
    if (_lastSceneVersion != currentSceneVersion) {
        RZ_UI_EVENT("hydra.scene", "{} -> {}", _lastSceneVersion, currentSceneVersion);
        needStartRender = true;
        _lastSceneVersion = currentSceneVersion;
    }

    // Likewise the render settings.
    HdRenderDelegate* renderDelegate = GetRenderIndex()->GetRenderDelegate();
    static const TfToken synchronousRenderSetting("RuzinoSynchronousRender");
    const bool synchronousRender =
        renderDelegate->GetRenderSetting(synchronousRenderSetting)
            .GetWithDefault<bool>(false);
    int currentSettingsVersion = renderDelegate->GetRenderSettingsVersion();
    if (_lastSettingsVersion != currentSettingsVersion) {
        RZ_UI_EVENT("hydra.settings", "{} -> {}", _lastSettingsVersion, currentSettingsVersion);
        {
            ui_trace::Scope wait("hydra.stop_render", 250);
            _renderThread->StopRender();
        }
        _lastSettingsVersion = currentSettingsVersion;

        needStartRender = true;
    }

    // Determine whether we need to update the renderer camera.

    const GfMatrix4d view = renderPassState->GetWorldToViewMatrix();
    const GfMatrix4d proj = renderPassState->GetProjectionMatrix();
    const GfRect2i dataWindow = _GetDataWindow(renderPassState);

    if (_camera != renderPassState->GetCamera() ||
        _viewMatrix != view || _projMatrix != proj ||
        _dataWindow != dataWindow) {
        RZ_UI_EVENT("hydra.camera", "view={} projection={} window={}",
                    _viewMatrix != view, _projMatrix != proj,
                    _dataWindow != dataWindow);
        _camera = renderPassState->GetCamera();
        _viewMatrix = view;
        _projMatrix = proj;
        _dataWindow = dataWindow;

        {
            ui_trace::Scope wait("hydra.stop_render", 250);
            _renderThread->StopRender();
        }
        _renderer->renderTimeUpdateCamera(renderPassState);

        needStartRender = true;
    }

    // Determine whether we need to update the renderer AOV bindings.

    HdRenderPassAovBindingVector aovBindings =
        renderPassState->GetAovBindings();
    if (_aovBindings != aovBindings) {
        ui_trace::emit("hydra.aov_changed");
        _aovBindings = aovBindings;
        {
            ui_trace::Scope wait("hydra.stop_render", 250);
            _renderThread->StopRender();
        }
        _renderer->SetAovBindings(aovBindings);
        // In general, the render thread clears aov bindings, but make sure
        // they are cleared initially on this thread.
        _renderer->Clear();
        needStartRender = true;
    }

    if (_renderer->nodetree_modified(false)) {
        ui_trace::emit("hydra.graph_changed");
        _renderer->Clear();

        needStartRender = true;
    }

    TF_VERIFY(!_aovBindings.empty(), "No aov bindings to render into");
    if (synchronousRender || needStartRender) {
        _renderer->MarkAovBuffersUnconverged();
        _renderer->Clear();
        if (synchronousRender) {
            // Complete the render callback before the host waits for GPU
            // completion or collects shared command-list resources.
            _renderer->Render(nullptr);
        }
        else {
            _renderThread->StartRender();
        }
    }
}

bool Hd_RUZINO_RenderPass::IsConverged() const
{
    // Otherwise, check the convergence of all attachments.
    for (size_t i = 0; i < _aovBindings.size(); ++i) {
        if (_aovBindings[i].renderBuffer &&
            !_aovBindings[i].renderBuffer->IsConverged()) {
            return false;
        }
    }
    return true;
}

RUZINO_NAMESPACE_CLOSE_SCOPE
