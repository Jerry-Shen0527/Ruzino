#include "stage/graph_exchange.h"

#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/stage.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <set>

#include "nodes/core/io/json.hpp"
#include "nodes/core/node.hpp"
#include "nodes/core/node_tree.hpp"
#include "stage/animation.h"
#include "stage/stage.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE
namespace animation {

struct Port {
    entt::meta_any value;
    uint64_t revision;
};

struct GraphResult {
    std::map<std::string, Port> outputs;
    // A read of a missing port subscribes to revision zero, so adding it
    // repairs the consumer even when the last attempt failed.
    using Address = std::pair<std::string, std::string>;
    std::map<Address, uint64_t> reads;
    std::map<std::string, std::string> targets;
    std::map<std::string, pxr::VtValue> usd_inputs;
    std::optional<pxr::UsdTimeCode> sampled_time;

    uint64_t revision(const std::string& name) const
    {
        auto it = outputs.find(name);
        return it == outputs.end() ? 0 : it->second.revision;
    }
};

namespace {
    // Socket exchange needs no type list. Only a deliberate crossing of
    // the USD boundary needs a mapping to concrete Sdf value types.
    template<class F>
    void for_usd_type(F&& f)
    {
        f.template operator()<bool>();
        f.template operator()<int>();
        f.template operator()<float>();
        f.template operator()<double>();
        f.template operator()<std::string>();
        f.template operator()<pxr::GfVec2f>();
        f.template operator()<pxr::GfVec3f>();
        f.template operator()<pxr::GfVec4f>();
    }

    pxr::VtValue to_usd(const entt::meta_any& value)
    {
        pxr::VtValue result;
        for_usd_type([&]<typename T>() {
            if (auto* v = value.try_cast<T>())
                result = pxr::VtValue(*v);
        });
        return result;
    }

    entt::meta_any from_usd(const pxr::VtValue& value)
    {
        entt::meta_any result;
        for_usd_type([&]<typename T>() {
            if (value.IsHolding<T>())
                result =
                    entt::meta_any{ get_entt_ctx(), value.UncheckedGet<T>() };
        });
        return result;
    }

    struct Source {
        std::string path;
        std::shared_ptr<const GraphResult> result;
    };
    struct Exchange {
        std::map<std::string, Source> sources;
        std::shared_ptr<GraphResult> next = std::make_shared<GraphResult>();

        bool changed(const GraphResult& previous) const
        {
            if (next->targets != previous.targets ||
                next->usd_inputs != previous.usd_inputs)
                return true;
            for (const auto& [address, revision] : previous.reads) {
                auto it = sources.find(address.first);
                if (it == sources.end() ||
                    it->second.result->revision(address.second) != revision)
                    return true;
            }
            return false;
        }
    };
    // Revisions are unique across graph lifetimes (including delete and
    // recreate at the same path). No value is stored in a global cache.
    std::atomic<uint64_t> next_revision{ 1 };
    using Key = std::pair<const pxr::UsdStage*, std::string>;
    std::mutex exchange_mutex;
    std::map<Key, Exchange*> active;
    Key key(const GeomPayload& p)
    {
        return { p.stage.operator->(), p.prim_path.GetString() };
    }
    struct Scope {
        Key id;
        Scope(const GeomPayload& p, Exchange& x) : id(key(p))
        {
            std::lock_guard lock(exchange_mutex);
            if (!active.emplace(id, &x).second)
                throw std::runtime_error("Recursive geometry cook");
        }
        ~Scope()
        {
            std::lock_guard lock(exchange_mutex);
            active.erase(id);
        }
    };
}  // namespace

bool publish_output(
    const GeomPayload& p,
    const std::string& name,
    entt::meta_any value)
{
    if (!p.stage || name.empty() || !value || !value.base().owner())
        return false;
    std::lock_guard lock(exchange_mutex);
    auto it = active.find(key(p));
    return it != active.end() &&
           it->second->next->outputs.emplace(name, Port{ std::move(value), 0 })
               .second;
}

entt::meta_any read_output(
    const GeomPayload& p,
    const std::string& source,
    const std::string& port)
{
    if (!p.stage)
        return {};
    std::lock_guard lock(exchange_mutex);
    auto it = active.find(key(p));
    if (it == active.end())
        return {};
    auto& x = *it->second;
    auto src = x.sources.find(source);
    if (src == x.sources.end())
        return {};
    const auto& result = *src->second.result;
    x.next->reads[{ source, port }] = result.revision(port);
    auto value = result.outputs.find(port);
    return value == result.outputs.end() ? entt::meta_any{}
                                         : value->second.value;
}

entt::meta_any read_usd_input(
    const GeomPayload& p,
    const std::string& attribute)
{
    if (!p.stage)
        return {};
    std::lock_guard lock(exchange_mutex);
    auto it = active.find(key(p));
    if (it == active.end())
        return {};
    auto& inputs = it->second->next->usd_inputs;
    auto found = inputs.find(attribute);
    return found == inputs.end() ? entt::meta_any{} : from_usd(found->second);
}

bool publish_geometry(
    const GeomPayload& p,
    const std::string& port,
    const Geometry& geometry)
{
    return publish_output(p, port, entt::meta_any{ get_entt_ctx(), geometry });
}

bool read_geometry_port(
    const GeomPayload& p,
    const std::string& path,
    const std::string& port,
    Geometry& out)
{
    auto value = read_output(p, path, port);
    if (auto* geometry = value.try_cast<Geometry>()) {
        out = *geometry;
        return true;
    }
    return false;
}

pxr::VtValue WithDynamicLogicPrim::output_value(const std::string& port) const
{
    if (!graph_result || !status || !status->error.empty())
        return {};
    auto it = graph_result->outputs.find(port);
    return it == graph_result->outputs.end() ? pxr::VtValue{}
                                             : to_usd(it->second.value);
}

bool WithDynamicLogicPrim::is_static_graph(const pxr::UsdPrim& prim)
{
    if (!prim)
        return false;
    bool enabled = false;
    auto attr = prim.GetAttribute(pxr::TfToken("graph:static"));
    return attr && attr.Get(&enabled) && enabled;
}

namespace {
    // Node-editor layout, selection and zoom share node_json with the graph.
    // Parse only when the USD string changed, never on a cache hit.
    enum class Edit { Layout, Defaults, Topology };
    Edit compare_graphs(
        const std::string& a,
        const std::string& b,
        std::vector<uint64_t>& changed)
    {
        auto before = nlohmann::json::parse(a, nullptr, false);
        auto after = nlohmann::json::parse(b, nullptr, false);
        if (!before.is_object() || !after.is_object() ||
            before["nodes_info"] != after["nodes_info"])
            return Edit::Topology;
        // NodeTree::deserialize regenerates link IDs. Compare the wiring.
        auto connections = [](const nlohmann::json& links) {
            std::multiset<std::pair<uint64_t, uint64_t>> pins;
            for (const auto& link : links)
                pins.emplace(
                    link.at("StartPinID").get<uint64_t>(),
                    link.at("EndPinID").get<uint64_t>());
            return pins;
        };
        if (before["links_info"] != after["links_info"] &&
            connections(before["links_info"]) !=
                connections(after["links_info"]))
            return Edit::Topology;
        auto& old = before["sockets_info"];
        auto& current = after["sockets_info"];
        if (old.size() != current.size())
            return Edit::Topology;
        for (auto& [key, value] : current.items()) {
            if (!old.contains(key))
                return Edit::Topology;
            auto& previous = old[key];
            if (previous == value)
                continue;
            previous.erase("value");
            value.erase("value");
            if (previous != value)
                return Edit::Topology;
            changed.push_back(value.at("ID").get<uint64_t>());
        }
        return changed.empty() ? Edit::Layout : Edit::Defaults;
    }

    bool apply_defaults(
        NodeTree& tree,
        const NodeTree& fresh,
        NodeTreeExecutor& executor,
        const std::vector<uint64_t>& changed)
    {
        for (auto id : changed) {
            auto* input = tree.find_pin(SocketID(id));
            auto* src = fresh.find_pin(SocketID(id));
            if (!input || !src || input->in_out != PinKind::Input ||
                !src->dataField.value || input->type_info != src->type_info)
                return false;
        }
        for (auto id : changed) {
            auto* input = tree.find_pin(SocketID(id));
            input->dataField.value =
                fresh.find_pin(SocketID(id))->dataField.value;
            executor.notify_node_dirty(input->node);
        }
        return true;
    }

    bool is_input(const Node& node)
    {
        if (!node.REQUIRED || !node.typeinfo)
            return false;
        auto& name = node.typeinfo->id_name;
        return name == "object_info" || name == "get_output";
    }

    bool is_usd_input(const Node& node)
    {
        return node.REQUIRED && node.typeinfo &&
               node.typeinfo->id_name == "usd_input";
    }

    std::string resolve_source(const pxr::UsdPrim& prim, const std::string& ref)
    {
        if (ref.starts_with("/"))
            return ref;
        if (!ref.starts_with("graph:source:") ||
            !pxr::SdfPath::IsValidNamespacedIdentifier(ref))
            throw std::runtime_error(
                "Expected an absolute prim path or graph:source: relationship");
        auto rel = prim.GetRelationship(pxr::TfToken(ref));
        pxr::SdfPathVector targets;
        if (!rel || !rel.GetForwardedTargets(&targets) || targets.size() != 1 ||
            !targets.front().IsPrimPath())
            throw std::runtime_error(ref + " requires exactly one target prim");
        return targets.front().GetString();
    }

    void finish_ports(
        GraphResult& next,
        const GraphResult* previous,
        GraphCookStatus& status)
    {
        for (auto& [name, port] : next.outputs) {
            if (previous) {
                auto it = previous->outputs.find(name);
                if (it != previous->outputs.end() &&
                    it->second.value.type().info() ==
                        port.value.type().info() &&
                    it->second.value == port.value)
                    port.revision = it->second.revision;
            }
            if (!port.revision)
                port.revision =
                    next_revision.fetch_add(1, std::memory_order_relaxed);
            status.outputs.emplace(
                name,
                GraphCookStatus::Output{ get_type_name(port.value.type()),
                                         port.revision,
                                         !to_usd(port.value).IsEmpty() });
        }
    }

    std::string literal(NodeSocket* socket)
    {
        return socket && socket->directly_linked_links.empty()
                   ? socket->default_value_typed<std::string>()
                   : std::string{};
    }

    std::shared_ptr<GraphCookStatus> snapshot(
        NodeTree* tree,
        uint64_t count,
        const std::string& error = {},
        const Node* blocked = nullptr,
        const Exchange* exchange = nullptr)
    {
        auto result = std::make_shared<GraphCookStatus>();
        result->cook_count = count;
        result->error = error;
        if (!tree)
            return result;
        for (auto& node : tree->nodes) {
            auto& entry = result->nodes.emplace_back();
            entry.id = node->ID.Get();
            entry.required = node->REQUIRED;
            if (is_input(*node)) {
                entry.upstream = literal(node->get_input_socket("Prim Path"));
                entry.port = literal(node->get_input_socket("Port"));
                if (exchange) {
                    auto it = exchange->sources.find(entry.upstream);
                    if (it != exchange->sources.end())
                        entry.upstream = it->second.path;
                }
            }
            // Preflight failures must never show diagnostics of a prior cook.
            if (error.empty()) {
                entry.missing_input = node->MISSING_INPUT;
                entry.error = node->execution_failed;
            }
            else if (node.get() == blocked) {
                entry.error = error;
                result->cause = entry.id;
            }
        }
        return result;
    }
}  // namespace

void WithDynamicLogicPrim::update_all(
    const std::vector<WithDynamicLogicPrim*>& drivers,
    float dt)
{
    std::map<std::string, WithDynamicLogicPrim*> graphs;
    for (auto* d : drivers) {
        if (!d->prim)
            continue;
        if (is_static_graph(d->prim))
            graphs.emplace(d->prim.GetPath().GetString(), d);
        else {
            d->graph_result.reset();
            d->request_cook();
            d->update(dt);
        }
    }

    std::set<std::string> visiting, complete;
    std::function<bool(const std::string&)> cook;
    // A quiet graph needs only its subscription list. Relationship forwarding
    // can change on a different prim, so always resolve such bindings.
    auto unchanged = [&](const GraphResult& old, Stage& stage) {
        if (old.sampled_time && *old.sampled_time != stage.get_render_time())
            return false;
        for (const auto& [ref, target] : old.targets) {
            if (ref != target || !graphs.contains(target) ||
                visiting.contains(target) || !cook(target))
                return false;
        }
        for (const auto& [address, revision] : old.reads) {
            const auto& source = graphs.at(address.first)->graph_result;
            if (source->revision(address.second) != revision)
                return false;
        }
        return true;
    };
    cook = [&](const std::string& path) {
        auto& d = *graphs.at(path);
        if (complete.count(path))
            return d.status->error.empty();
        visiting.insert(path);
        if (!d.source_dirty && d.status && d.graph_result &&
            unchanged(*d.graph_result, *d.stage_)) {
            visiting.erase(path);
            complete.insert(path);
            return d.status->error.empty();
        }
        const Node* blocked = nullptr;
        Exchange x;
        try {
            auto old = d.graph_result;
            bool rebuild = !d.status || (!old && d.status->nodes.empty());
            bool dirty = rebuild || !old;
            if (d.source_dirty) {
                std::string source;
                auto attr = d.prim.GetAttribute(pxr::TfToken("node_json"));
                if (!attr || !attr.Get(&source) || source.empty())
                    throw std::runtime_error("Missing node_json " + path);
                if (d.tree_desc_cache != source) {
                    std::vector<uint64_t> changed;
                    auto edit =
                        compare_graphs(d.tree_desc_cache, source, changed);
                    if (edit != Edit::Layout) {
                        auto tree =
                            std::make_shared<NodeTree>(node_tree_descriptor);
                        tree->deserialize(source);
                        if (rebuild || edit == Edit::Topology ||
                            !apply_defaults(
                                *d.node_tree,
                                *tree,
                                *d.node_tree_executor,
                                changed)) {
                            d.node_tree = std::move(tree);
                            rebuild = true;
                        }
                        dirty = true;
                        d.status.reset();
                    }
                    d.tree_desc_cache = std::move(source);
                }
                d.source_dirty = false;
            }

            // The eager plan owns reachability. Keep the plan and its COW
            // results on a parameter edit so independent geometry is stable.
            if (rebuild) {
                d.node_tree_executor = create_node_tree_executor({});
                d.node_tree_executor->prepare_tree(d.node_tree.get());
            }
            for (auto& node : d.node_tree->nodes) {
                if (is_usd_input(*node)) {
                    blocked = node.get();
                    auto name = literal(node->get_input_socket("Attribute"));
                    if (!name.starts_with("inputs:") ||
                        !pxr::SdfPath::IsValidNamespacedIdentifier(name))
                        throw std::runtime_error(
                            "USD Input requires a literal inputs: attribute");
                    auto attr = d.prim.GetAttribute(pxr::TfToken(name));
                    auto& value = x.next->usd_inputs[name];
                    if (attr) {
                        auto time = d.stage_->get_render_time();
                        if (attr.ValueMightBeTimeVarying())
                            x.next->sampled_time = time;
                        attr.Get(&value, time);
                    }
                    blocked = nullptr;
                    continue;
                }
                if (!is_input(*node))
                    continue;
                blocked = node.get();
                auto ref = literal(node->get_input_socket("Prim Path"));
                auto upstream = resolve_source(d.prim, ref);
                auto& binding = x.sources[ref];
                binding.path = upstream;
                if (!graphs.count(upstream))
                    throw std::runtime_error(
                        "Missing static graph " + upstream);
                if (visiting.count(upstream))
                    throw std::runtime_error(
                        "Graph dependency cycle at " + upstream);
                if (!cook(upstream))
                    throw std::runtime_error(
                        "Upstream graph failed " + upstream + " - " +
                        graphs.at(upstream)->status->error);
                binding.result = graphs.at(upstream)->graph_result;
                x.next->targets[ref] = upstream;
                blocked = nullptr;
            }

            if (dirty || x.changed(*old)) {
                // Re-record all reads, including dynamically computed port
                // names. The executor propagates changes by socket equality.
                for (auto& node : d.node_tree->nodes)
                    if (is_input(*node) || is_usd_input(*node))
                        d.node_tree_executor->notify_node_dirty(node.get());
                auto& payload =
                    d.node_tree_executor->get_global_payload<GeomPayload&>();
                payload.stage = d.prim.GetStage();
                payload.prim_path = payload.modifier_input_path =
                    payload.modifier_output_path = d.prim.GetPath();
                payload.is_modifier_mode = true;
                payload.modifier_layer = d.stage_->get_modifier_layer();
                payload.current_time = pxr::UsdTimeCode::Default();
                {
                    Scope active_cook(payload, x);
                    d.node_tree_executor->execute_tree(d.node_tree.get());
                }
                auto report = snapshot(
                    d.node_tree.get(), d.static_cooks, {}, nullptr, &x);
                // Prefer the source error over downstream missing-input noise.
                const Node* cause = nullptr;
                for (auto& n : d.node_tree->nodes) {
                    if (n->execution_failed.empty() && !n->MISSING_INPUT)
                        continue;
                    if (!cause || !n->MISSING_INPUT)
                        cause = n.get();
                    if (!n->MISSING_INPUT)
                        break;
                }
                if (cause) {
                    x.next->outputs.clear();
                    report->cause = cause->ID.Get();
                    report->error = std::string(cause->ui_name) + " - " +
                                    cause->execution_failed;
                    spdlog::error("Static graph {}: {}", path, report->error);
                }
                else {
                    finish_ports(*x.next, old.get(), *report);
                    report->cook_count = ++d.static_cooks;
                    spdlog::debug("Cooked static geometry {}", path);
                }
                // Cache a failed attempt against the same input revisions,
                // without publishing partial ports. Edits and Run retry it.
                d.graph_result = std::move(x.next);
                d.status = std::move(report);
            }
            else {
                old->sampled_time = x.next->sampled_time;
            }
        }
        catch (const std::exception& e) {
            d.graph_result.reset();
            if (!d.status || d.status->error != e.what()) {
                d.status = snapshot(
                    blocked ? d.node_tree.get() : nullptr,
                    d.static_cooks,
                    e.what(),
                    blocked,
                    &x);
                spdlog::error("Static graph {}: {}", path, e.what());
            }
        }
        visiting.erase(path);
        complete.insert(path);
        return d.status->error.empty();
    };
    for (const auto& [path, d] : graphs)
        cook(path);
}
}  // namespace animation
RUZINO_NAMESPACE_CLOSE_SCOPE
