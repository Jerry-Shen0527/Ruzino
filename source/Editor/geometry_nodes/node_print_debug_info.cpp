#include <sstream>

#include "geom_node_base.h"
#include "spdlog/spdlog.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(print_debug_info)
{
    b.add_input<entt::meta_any>("Variable");
}

NODE_EXECUTION_FUNCTION(print_debug_info)
{
    entt::meta_any storage = params.get_input<entt::meta_any>("Variable");
    if (storage.allow_cast<float>()) {
        std::ostringstream out;
        out << storage.cast<float>();
        spdlog::info("{}", out.str());
    }
    return true;
}

NODE_DECLARATION_REQUIRED(print_debug_info);

NODE_DECLARATION_UI(print_debug_info);
NODE_DEF_CLOSE_SCOPE
