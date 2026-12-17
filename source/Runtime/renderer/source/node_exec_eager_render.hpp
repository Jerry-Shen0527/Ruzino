#pragma once

#include <set>
#include <vector>

#include "frame_resources.hpp"
#include "hd_RUZINO/render_global_payload.hpp"
#include "nodes/core/node_exec.hpp"
#include "nodes/core/node_exec_eager.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

class EagerNodeTreeExecutorRender : public EagerNodeTreeExecutor {
   protected:
    void plan_built() override;
    void try_storage() override;
    void remove_storage(const std::string& key) override;

   public:
    EagerNodeTreeExecutorRender()
    {
        frame_history = true;
    }
    ~EagerNodeTreeExecutorRender() override;
    void execute_observed(NodeTree* tree, const StepObserver& observer) override;
    void finalize(NodeTree* tree) override;

    void reset_allocator() override;

   private:
    void execute_frame(NodeTree* tree, const StepObserver& observer);
    FrameResources<entt::meta_any> frame;
    std::vector<RenderResources::Pass::ReuseHints> pass_hints;
    ResourceAllocator& resource_allocator()
    {
        return global_payload.cast<RenderGlobalPayload&>().resource_allocator;
    }
};

RUZINO_NAMESPACE_CLOSE_SCOPE
