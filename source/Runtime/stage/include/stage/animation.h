#pragma once
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/prim.h>
#include <stage/api.h>
#include <mutex>

#include <vector>

#include "nodes/core/node_exec.hpp"
#include "nodes/system/node_system.hpp"
#include "stage/graph_status.h"

namespace Ruzino {
class Stage;
}

RUZINO_NAMESPACE_OPEN_SCOPE
namespace animation {

// ============================================================================
// Modifier Stack Support
// ============================================================================

struct ModifierInfo {
    std::string name;
    int order = 0;
    bool enabled = true;
    std::string node_graph_json;
};

struct ModifierStack {
    std::vector<ModifierInfo> modifiers;
    pxr::SdfLayerHandle modifier_layer;

    bool empty() const
    {
        return modifiers.empty();
    }
    size_t size() const
    {
        return modifiers.size();
    }
};

// ============================================================================
// Dynamic Logic Base Classes
// ============================================================================

class STAGE_API WithDynamicLogic {
   public:
    WithDynamicLogic(Stage* stage);
    virtual ~WithDynamicLogic() = default;
    virtual void update(float delta_time) const = 0;

   protected:
    Stage* stage_;
};

class STAGE_API WithDynamicLogicPrim : public WithDynamicLogic {
   public:
    WithDynamicLogicPrim(Stage* stage) : WithDynamicLogic(stage)
    {
    }
    WithDynamicLogicPrim(const pxr::UsdPrim& prim, Stage* stage);

    WithDynamicLogicPrim(const WithDynamicLogicPrim& prim);
    WithDynamicLogicPrim& operator=(const WithDynamicLogicPrim& prim);

    void update(float delta_time) const override;
    static void update_all(const std::vector<WithDynamicLogicPrim*>&, float);
    static bool is_static_graph(const pxr::UsdPrim& prim);
    uint64_t cook_count() const
    {
        return static_cooks;
    }
    std::shared_ptr<const GraphCookStatus> cook_status() const
    {
        return status;
    }
    void request_cook()
    {
        status.reset();
        source_dirty = true;
    }
    void invalidate_graph_source() { source_dirty = true; }
    pxr::VtValue output_value(const std::string& port) const;
    static bool is_animatable(const pxr::UsdPrim& prim);

    // Each prim independently decides whether simulation should proceed
    bool should_simulate() const
    {
        return prim_render_time >= prim_current_time;
    }

    pxr::UsdTimeCode get_prim_current_time() const
    {
        return prim_current_time;
    }
    void set_prim_current_time(pxr::UsdTimeCode time)
    {
        prim_current_time = time;
    }

    pxr::UsdTimeCode get_prim_render_time() const
    {
        return prim_render_time;
    }
    void set_prim_render_time(pxr::UsdTimeCode time)
    {
        prim_render_time = time;
    }

    void clear_time_samples(const pxr::UsdPrim& prim) const;

   private:
    void update_single_modifier(float delta_time) const;
    void update_modifier_stack(float delta_time) const;
    ModifierStack load_modifier_stack(const pxr::UsdPrim& prim) const;
    void ensure_modifier_layer() const;

    uint64_t static_cooks = 0;
    bool source_dirty = true;
    std::shared_ptr<const GraphCookStatus> status;
    std::shared_ptr<struct GraphResult> graph_result;
    mutable bool simulation_begun = false;
    mutable bool use_modifier_mode = false;
    mutable ModifierStack modifier_stack_;

    pxr::UsdPrim prim;

    std::shared_ptr<NodeTree> node_tree;
    std::unique_ptr<NodeTreeExecutor> node_tree_executor;
    mutable std::string tree_desc_cache;

    // Each prim's independent time code
    mutable pxr::UsdTimeCode prim_current_time = pxr::UsdTimeCode(0.0f);
    mutable pxr::UsdTimeCode prim_render_time = pxr::UsdTimeCode(0.0f);

    static std::shared_ptr<NodeTreeDescriptor> node_tree_descriptor;
    static std::once_flag init_once;
};

}  // namespace animation

RUZINO_NAMESPACE_CLOSE_SCOPE
