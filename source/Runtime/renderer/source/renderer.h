#pragma once
#include "api.h"
#include "camera.h"
#include "pxr/imaging/hd/aov.h"
#include "pxr/imaging/hd/renderThread.h"
#include "pxr/pxr.h"

RUZINO_NAMESPACE_OPEN_SCOPE
class Hd_RUZINO_RenderParam;
using namespace pxr;
class Hd_RUZINO_Renderer {
   public:
    explicit Hd_RUZINO_Renderer(Hd_RUZINO_RenderParam* render_param);

    virtual ~Hd_RUZINO_Renderer();
    void SetAovBindings(const HdRenderPassAovBindingVector& aovBindings);
    virtual void Render(HdRenderThread* render_thread);
    void PrewarmPathTracing();
    bool ColorAovTopLeft() const { return color_aov_top_left_; }
    void Clear();

    void MarkAovBuffersUnconverged();

    void renderTimeUpdateCamera(
        const HdRenderPassStateSharedPtr& renderPassState);
    bool nodetree_modified();
    bool nodetree_modified(bool new_status);

   protected:
    void _RenderTiles(
        HdRenderThread* renderThread,
        size_t tileStart,
        size_t tileEnd);
    static GfVec4f _GetClearColor(const VtValue& clearValue);

    bool _enableSceneColors;
    std::atomic<int> _completedSamples;

    int _ambientOcclusionSamples = 16;

    // The bound aovs for this renderer.
    HdRenderPassAovBindingVector _aovBindings;
    // Parsed AOV name tokens.
    HdParsedAovTokenVector _aovNames;
    // Do the aov bindings need to be re-validated?
    bool _aovBindingsNeedValidation = true;
    // Are the aov bindings valid?
    bool _aovBindingsValid = false;

    const Hd_RUZINO_Camera* camera_ = nullptr;
    Hd_RUZINO_RenderParam* render_param;
    bool path_tracing_prewarm_checked_ = false;
    bool color_aov_top_left_ = false;
    uint64_t origin_revision_ = 0;
    uint64_t origin_socket_ = 0;
};

RUZINO_NAMESPACE_CLOSE_SCOPE
