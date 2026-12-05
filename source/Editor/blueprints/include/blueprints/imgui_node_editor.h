#pragma once

#include <vector>

#include "blueprints/api.h"
#include "nodes/core/id.hpp"

#pragma push_macro("IMGUI_NODE_EDITOR_API")
#undef IMGUI_NODE_EDITOR_API
#define IMGUI_NODE_EDITOR_API BLUEPRINTS_API
#include <ImGuiNodeEditor/imgui_node_editor.h>
#pragma pop_macro("IMGUI_NODE_EDITOR_API")

namespace Ruzino::ax::NodeEditor {
namespace upstream = ::ax::NodeEditor;
using namespace upstream;
using upstream::PinKind;
using Ruzino::LinkId;
using Ruzino::NodeId;
using Ruzino::SocketID;

namespace detail {
inline upstream::NodeId editor_id(NodeId id) { return upstream::NodeId(id.Get()); }
inline upstream::LinkId editor_id(LinkId id) { return upstream::LinkId(id.Get()); }
inline upstream::PinId editor_id(SocketID id) { return upstream::PinId(id.Get()); }

template<class EditorId, class GraphId>
struct OutputId {
    GraphId* graph_id;
    EditorId editor_id{};

    EditorId* out() { return graph_id ? &editor_id : nullptr; }
    void copy() const
    {
        if (graph_id)
            *graph_id = GraphId(editor_id.Get());
    }
};

template<class EditorId, class GraphId, class Read>
bool read_id(GraphId* id, Read read)
{
    OutputId<EditorId, GraphId> output{id};
    if (!read(output.out()))
        return false;
    output.copy();
    return true;
}

template<class EditorId, class GraphId>
int read_ids(GraphId* ids, int size, int (*read)(EditorId*, int))
{
    if (!ids || size <= 0)
        return read(nullptr, 0);
    std::vector<EditorId> native(size);
    const int count = read(native.data(), size);
    for (int i = 0; i < count; ++i)
        ids[i] = GraphId(native[i].Get());
    return count;
}
}  // namespace detail

inline void BeginNode(NodeId id) { upstream::BeginNode(detail::editor_id(id)); }
inline void BeginPin(SocketID id, PinKind kind)
{
    upstream::BeginPin(detail::editor_id(id), kind);
}
inline bool BeginGroupHint(NodeId id) { return upstream::BeginGroupHint(detail::editor_id(id)); }
inline ImDrawList* GetNodeBackgroundDrawList(NodeId id)
{
    return upstream::GetNodeBackgroundDrawList(detail::editor_id(id));
}
inline void SetNodePosition(NodeId id, const ImVec2& position)
{
    upstream::SetNodePosition(detail::editor_id(id), position);
}
inline void SetGroupSize(NodeId id, const ImVec2& size)
{
    upstream::SetGroupSize(detail::editor_id(id), size);
}
inline ImVec2 GetNodePosition(NodeId id) { return upstream::GetNodePosition(detail::editor_id(id)); }
inline ImVec2 GetNodeSize(NodeId id) { return upstream::GetNodeSize(detail::editor_id(id)); }
inline void CenterNodeOnScreen(NodeId id) { upstream::CenterNodeOnScreen(detail::editor_id(id)); }
inline void SetNodeZPosition(NodeId id, float z) { upstream::SetNodeZPosition(detail::editor_id(id), z); }
inline float GetNodeZPosition(NodeId id) { return upstream::GetNodeZPosition(detail::editor_id(id)); }
inline void RestoreNodeState(NodeId id) { upstream::RestoreNodeState(detail::editor_id(id)); }

inline bool Link(LinkId id, SocketID start, SocketID end, const ImVec4& color = ImVec4(1, 1, 1, 1), float thickness = 1.0f)
{
    return upstream::Link(detail::editor_id(id), detail::editor_id(start), detail::editor_id(end), color, thickness);
}
inline void Flow(LinkId id, FlowDirection direction = FlowDirection::Forward)
{
    upstream::Flow(detail::editor_id(id), direction);
}
inline bool QueryNewLink(SocketID* start, SocketID* end)
{
    detail::OutputId<upstream::PinId, SocketID> source{start}, target{end};
    if (!upstream::QueryNewLink(source.out(), target.out()))
        return false;
    source.copy();
    target.copy();
    return true;
}
inline bool QueryNewLink(SocketID* start, SocketID* end, const ImVec4& color, float thickness = 1.0f)
{
    detail::OutputId<upstream::PinId, SocketID> source{start}, target{end};
    if (!upstream::QueryNewLink(source.out(), target.out(), color, thickness))
        return false;
    source.copy();
    target.copy();
    return true;
}
inline bool QueryNewNode(SocketID* id)
{
    return detail::read_id<upstream::PinId>(id, [](upstream::PinId* pin) {
        return upstream::QueryNewNode(pin);
    });
}
inline bool QueryNewNode(SocketID* id, const ImVec4& color, float thickness = 1.0f)
{
    return detail::read_id<upstream::PinId>(id, [&](upstream::PinId* pin) {
        return upstream::QueryNewNode(pin, color, thickness);
    });
}
inline bool QueryDeletedNode(NodeId* id)
{
    return detail::read_id<upstream::NodeId>(id, upstream::QueryDeletedNode);
}
inline bool QueryDeletedLink(LinkId* id, SocketID* start = nullptr, SocketID* end = nullptr)
{
    detail::OutputId<upstream::LinkId, LinkId> link{id};
    detail::OutputId<upstream::PinId, SocketID> source{start}, target{end};
    if (!upstream::QueryDeletedLink(link.out(), source.out(), target.out()))
        return false;
    link.copy();
    source.copy();
    target.copy();
    return true;
}
inline bool GetLinkPins(LinkId id, SocketID* start, SocketID* end)
{
    detail::OutputId<upstream::PinId, SocketID> source{start}, target{end};
    if (!upstream::GetLinkPins(detail::editor_id(id), source.out(), target.out()))
        return false;
    source.copy();
    target.copy();
    return true;
}

inline int GetSelectedNodes(NodeId* ids, int count)
{
    // Selection queries use a zero count to mean no output.
    return count > 0 ? detail::read_ids(ids, count, upstream::GetSelectedNodes) : 0;
}
inline int GetSelectedLinks(LinkId* ids, int count)
{
    return count > 0 ? detail::read_ids(ids, count, upstream::GetSelectedLinks) : 0;
}
inline int GetActionContextNodes(NodeId* ids, int count)
{
    return count > 0 ? detail::read_ids(ids, count, upstream::GetActionContextNodes) : 0;
}
inline int GetActionContextLinks(LinkId* ids, int count)
{
    return count > 0 ? detail::read_ids(ids, count, upstream::GetActionContextLinks) : 0;
}
inline int GetOrderedNodeIds(NodeId* ids, int count)
{
    return detail::read_ids(ids, count, upstream::GetOrderedNodeIds);
}
inline bool IsNodeSelected(NodeId id) { return upstream::IsNodeSelected(detail::editor_id(id)); }
inline bool IsLinkSelected(LinkId id) { return upstream::IsLinkSelected(detail::editor_id(id)); }
inline void SelectNode(NodeId id, bool append = false) { upstream::SelectNode(detail::editor_id(id), append); }
inline void SelectLink(LinkId id, bool append = false) { upstream::SelectLink(detail::editor_id(id), append); }
inline void DeselectNode(NodeId id) { upstream::DeselectNode(detail::editor_id(id)); }
inline void DeselectLink(LinkId id) { upstream::DeselectLink(detail::editor_id(id)); }
inline bool DeleteNode(NodeId id) { return upstream::DeleteNode(detail::editor_id(id)); }
inline bool DeleteLink(LinkId id) { return upstream::DeleteLink(detail::editor_id(id)); }
inline bool HasAnyLinks(NodeId id) { return upstream::HasAnyLinks(detail::editor_id(id)); }
inline bool HasAnyLinks(SocketID id) { return upstream::HasAnyLinks(detail::editor_id(id)); }
inline int BreakLinks(NodeId id) { return upstream::BreakLinks(detail::editor_id(id)); }
inline int BreakLinks(SocketID id) { return upstream::BreakLinks(detail::editor_id(id)); }
inline bool PinHadAnyLinks(SocketID id) { return upstream::PinHadAnyLinks(detail::editor_id(id)); }

inline bool ShowNodeContextMenu(NodeId* id)
{
    return detail::read_id<upstream::NodeId>(id, upstream::ShowNodeContextMenu);
}
inline bool ShowPinContextMenu(SocketID* id)
{
    return detail::read_id<upstream::PinId>(id, upstream::ShowPinContextMenu);
}
inline bool ShowLinkContextMenu(LinkId* id)
{
    return detail::read_id<upstream::LinkId>(id, upstream::ShowLinkContextMenu);
}
inline NodeId GetHoveredNode() { return NodeId(upstream::GetHoveredNode().Get()); }
inline SocketID GetHoveredPin() { return SocketID(upstream::GetHoveredPin().Get()); }
inline LinkId GetHoveredLink() { return LinkId(upstream::GetHoveredLink().Get()); }
inline NodeId GetDoubleClickedNode() { return NodeId(upstream::GetDoubleClickedNode().Get()); }
inline SocketID GetDoubleClickedPin() { return SocketID(upstream::GetDoubleClickedPin().Get()); }
inline LinkId GetDoubleClickedLink() { return LinkId(upstream::GetDoubleClickedLink().Get()); }
}  // namespace Ruzino::ax::NodeEditor
