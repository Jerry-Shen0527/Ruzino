#ifdef GEOM_USD_EXTENSION
#include "geom_node_base.h"
#include "stage/graph_exchange.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(publish_output)
{
    b.add_input<entt::meta_any>("Value");
    b.add_input<std::string>("Port").default_val("Value");
}
NODE_EXECUTION_FUNCTION(publish_output)
{
    auto port = params.get_input<std::string>("Port");
    if (!animation::publish_output(
            params.get_global_payload<GeomPayload&>(),
            port,
            params.get_input<entt::meta_any>("Value"))) {
        params.set_error(
            ("Publish Output needs a static graph, an owned value and a "
             "unique non-empty port '" +
             port + "'")
                .c_str());
        return false;
    }
    return true;
}
NODE_DECLARATION_REQUIRED(publish_output);
NODE_DECLARATION_UI(publish_output)
{
    return "Publish Output";
}

NODE_DECLARATION_FUNCTION(publish_geometry)
{
    b.add_input<Geometry>("Geometry");
    b.add_input<std::string>("Port").default_val("Geometry");
}
NODE_EXECUTION_FUNCTION(publish_geometry)
{
    if (!animation::publish_geometry(
            params.get_global_payload<GeomPayload&>(),
            params.get_input<std::string>("Port"),
            params.get_input<Geometry>("Geometry"))) {
        params.set_error(
            "Publish requires a static graph and a unique non-empty port");
        return false;
    }
    return true;
}
NODE_DECLARATION_REQUIRED(publish_geometry);
NODE_DECLARATION_UI(publish_geometry)
{
    return "Publish Geometry";
}
NODE_DEF_CLOSE_SCOPE
#endif
