#ifdef GEOM_USD_EXTENSION
#include "geom_node_base.h"
#include "stage/graph_exchange.h"

NODE_DEF_OPEN_SCOPE
namespace {
bool forward_value(ExeParams& params, entt::meta_any value)
{
    // Wildcards can link to a typed socket. Reject incompatible links
    // at the reader, before a consumer can cast an unexpected value.
    auto* out = params.node_.get_output_socket("Value");
    for (auto* target : out->directly_linked_sockets) {
        if (target->node->REQUIRED && target->type_info &&
            target->type_info.info() != value.type().info()) {
            params.set_error(("Port type " + get_type_name(value.type()) +
                              " does not match " + target->node->ui_name +
                              " / " + target->identifier + " (" +
                              get_type_name(target->type_info) + ")")
                                 .c_str());
            return false;
        }
    }
    // A wildcard may change type between cooks. Replace the container.
    force_get_output_to_execute<entt::meta_any>(params, "Value") =
        std::move(value);
    return true;
}
}  // namespace

NODE_DECLARATION_FUNCTION(get_output)
{
    b.add_input<std::string>("Prim Path").default_val("/World/Source");
    b.add_input<std::string>("Port").default_val("Value");
    b.add_output<entt::meta_any>("Value");
}
NODE_EXECUTION_FUNCTION(get_output)
{
    auto path = params.get_input<std::string>("Prim Path");
    auto port = params.get_input<std::string>("Port");
    auto value = animation::read_output(
        params.get_global_payload<GeomPayload&>(), path, port);
    if (!value) {
        params.set_error(("Unpublished output " + path + " / " + port).c_str());
        return false;
    }
    return forward_value(params, std::move(value));
}
NODE_DECLARATION_UI(get_output)
{
    return "Get Output";
}

NODE_DECLARATION_FUNCTION(usd_input)
{
    b.add_input<std::string>("Attribute").default_val("inputs:value");
    b.add_output<entt::meta_any>("Value");
}
NODE_EXECUTION_FUNCTION(usd_input)
{
    auto name = params.get_input<std::string>("Attribute");
    auto value = animation::read_usd_input(
        params.get_global_payload<GeomPayload&>(), name);
    if (!value) {
        params.set_error(("Missing or unsupported USD input " + name).c_str());
        return false;
    }
    return forward_value(params, std::move(value));
}
NODE_DECLARATION_UI(usd_input)
{
    return "USD Input";
}

NODE_DECLARATION_FUNCTION(object_info)
{
    b.add_input<std::string>("Prim Path").default_val("/World/Guide");
    b.add_input<std::string>("Port").default_val("Geometry");
    b.add_output<Geometry>("Geometry");
}
NODE_EXECUTION_FUNCTION(object_info)
{
    Geometry object;
    auto path = params.get_input<std::string>("Prim Path");
    auto port = params.get_input<std::string>("Port");
    if (!animation::read_geometry_port(
            params.get_global_payload<GeomPayload&>(), path, port, object)) {
        params.set_error(
            ("Unpublished geometry " + path + " / " + port).c_str());
        return false;
    }
    params.set_output("Geometry", std::move(object));
    return true;
}
NODE_DECLARATION_UI(object_info)
{
    return "Object Info";
}
NODE_DEF_CLOSE_SCOPE
#endif
