#pragma once

#include <unordered_map>

#include "GUI/viewport_events.h"
#include "GUI/window.h"
#include "blueprints/imgui_node_editor.h"
#include "imgui_stdlib.h"
#include "nodes/core/node_tree.hpp"
#include "nodes/ui/imgui.hpp"
#include "stage/graph_status.h"
#include "stage/stage.hpp"

// Geometry graphs may exchange ports only during a Stage tick. Keep editor
// state (including selection) local and consume the Stage's immutable report.
class GeometryGraphExecution final : public Ruzino::NodeGraphExecution {
   public:
    GeometryGraphExecution(
        Ruzino::Stage* stage,
        Ruzino::Window* window,
        const pxr::SdfPath& path)
        : stage_(stage),
          window_(window),
          path_(path)
    {
    }

    bool draw_header() override
    {
        auto current = stage_->graph_cook_status(path_);
        if (current != status_) {
            status_ = std::move(current);
            inputs_.clear();
            if (status_) {
                for (const auto& node : status_->nodes) {
                    if (!node.upstream.empty())
                        inputs_.push_back(&node);
                }
            }
        }
        if (!status_)
            return false;

        const bool failed = !status_->error.empty();
        ImGui::AlignTextToFramePadding();
        if (failed)
            ImGui::TextColored({ 1.f, .48f, .4f, 1.f }, "Stage failed");
        else if (status_->cook_count)
            ImGui::TextColored({ .42f, .85f, .61f, 1.f }, "Stage ready");
        else
            ImGui::TextDisabled("Stage pending");
        ImGui::SetItemTooltip(
            "%s\n%llu successful runs. Edits update automatically.",
            path_.GetText(),
            static_cast<unsigned long long>(status_->cook_count));
        ImGui::SameLine();
        if (ImGui::SmallButton("Run Graph"))
            request_run();
        ImGui::SetItemTooltip(
            "Re-evaluate this graph. Only consumers of changed outputs "
            "update.");

        if (!inputs_.empty()) {
            ImGui::SameLine();
            if (inputs_.size() == 1)
                draw_input(*inputs_.front(), false);
            else {
                if (ImGui::SmallButton("Inputs"))
                    ImGui::OpenPopup("Upstream graphs");
                if (ImGui::BeginPopup("Upstream graphs")) {
                    for (auto* input : inputs_)
                        draw_input(*input, true);
                    ImGui::EndPopup();
                }
            }
        }
        if (!status_->outputs.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Outputs")) {
                export_port_.clear();
                ImGui::OpenPopup("Published outputs");
            }
            if (ImGui::BeginPopup("Published outputs")) {
                draw_outputs();
                ImGui::EndPopup();
            }
        }
        if (failed) {
            if (status_->cause && ImGui::SmallButton("Locate"))
                locate_ = status_->cause;
            if (status_->cause)
                ImGui::SameLine();
            ImGui::TextWrapped("%s", status_->error.c_str());
        }
        ImGui::Separator();
        return true;
    }

    void sync_nodes(Ruzino::NodeTree& tree) override
    {
        // ed::Begin has restored persisted node IDs by this point.
        if (applied_ != status_ || revision_ != tree.topology_revision()) {
            std::unordered_map<
                uint64_t,
                const Ruzino::GraphCookStatus::NodeState*>
                states;
            for (const auto& state : status_->nodes)
                states.emplace(state.id, &state);
            for (auto& node : tree.nodes) {
                auto it = states.find(node->ID.Get());
                const auto* state = it == states.end() ? nullptr : it->second;
                node->REQUIRED = state && state->required;
                node->MISSING_INPUT = state && state->missing_input;
                node->execution_failed = state ? state->error : std::string{};
            }
            applied_ = status_;
            revision_ = tree.topology_revision();
        }
        if (locate_) {
            namespace ed = Ruzino::ax::NodeEditor;
            if (tree.find_node(Ruzino::NodeId(locate_))) {
                ed::SelectNode(ed::NodeId(locate_));
                ed::NavigateToSelection(true);
            }
            locate_ = 0;
        }
    }

    void request_run() override
    {
        stage_->request_graph_cook(path_);
    }

   private:
    void draw_outputs()
    {
        if (ImGui::BeginTable(
                "ports",
                4,
                ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Port");
            ImGui::TableSetupColumn("Socket type");
            ImGui::TableSetupColumn("Revision");
            ImGui::TableSetupColumn("USD");
            ImGui::TableHeadersRow();
            for (const auto& [name, info] : status_->outputs) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(info.type.c_str());
                ImGui::TableNextColumn();
                ImGui::Text(
                    "%llu", static_cast<unsigned long long>(info.revision));
                ImGui::TableNextColumn();
                if (!info.can_export) {
                    ImGui::TextDisabled("Runtime");
                    continue;
                }
                ImGui::PushID(name.c_str());
                if (ImGui::SmallButton("Snapshot...")) {
                    export_port_ = name;
                    export_attr_ = "outputs:" + name;
                    export_message_.clear();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (!export_port_.empty() && status_->outputs.contains(export_port_)) {
            ImGui::Separator();
            ImGui::Text("Save current value of %s", export_port_.c_str());
            ImGui::InputText("Attribute", &export_attr_);
            auto prim = stage_->get_usd_stage()->GetPrimAtPath(path_);
            bool valid =
                export_attr_.starts_with("outputs:") &&
                pxr::SdfPath::IsValidNamespacedIdentifier(export_attr_);
            bool exists = valid && prim.HasProperty(pxr::TfToken(export_attr_));
            ImGui::BeginDisabled(!valid);
            if (ImGui::Button(
                    exists ? "Update USD value" : "Create USD value")) {
                export_message_ =
                    stage_->export_graph_output(
                        path_, export_port_, export_attr_)
                        ? "Snapshot written to the current edit target."
                        : "Cannot write this property. Check its type, "
                          "connections and keys.";
            }
            ImGui::EndDisabled();
            if (!valid)
                ImGui::TextDisabled("Use a valid name such as outputs:wind.");
            else if (!export_message_.empty())
                ImGui::TextUnformatted(export_message_.c_str());
        }
    }

    void draw_input(const Ruzino::GraphCookStatus::NodeState& node, bool menu)
    {
        const auto& path = node.upstream;
        const auto upstream =
            path.starts_with("/") && pxr::SdfPath::IsValidPathString(path)
                ? stage_->graph_cook_status(pxr::SdfPath(path))
                : nullptr;
        const auto name = path.substr(path.find_last_of('/') + 1);
        ImGui::PushID(static_cast<int>(node.id));
        ImGui::BeginDisabled(!upstream);
        bool open =
            menu ? ImGui::Selectable((path + "  /  " + node.port).c_str())
                 : ImGui::SmallButton(("From " + name).c_str());
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::BeginTooltip();
            ImGui::Text("%s\n%s", path.c_str(), node.port.c_str());
            if (upstream && upstream->outputs.contains(node.port)) {
                const auto& port = upstream->outputs.at(node.port);
                ImGui::TextDisabled(
                    "%s  /  revision %llu",
                    port.type.c_str(),
                    static_cast<unsigned long long>(port.revision));
            }
            ImGui::EndTooltip();
        }
        ImGui::PopID();
        if (open) {
            auto title = "Node Graph: " + name + "##" + path;
            if (window_->get_widget(title))
                ImGui::SetWindowFocus(title.c_str());
            else
                window_->events().emit_any(
                    ViewportEvents::EDITOR_CREATION,
                    std::any(pxr::SdfPath(path)));
        }
    }

    Ruzino::Stage* stage_;
    Ruzino::Window* window_;
    pxr::SdfPath path_;
    std::shared_ptr<const Ruzino::GraphCookStatus> status_, applied_;
    std::vector<const Ruzino::GraphCookStatus::NodeState*> inputs_;
    std::string export_port_, export_attr_, export_message_;
    uint64_t revision_ = 0, locate_ = 0;
};
