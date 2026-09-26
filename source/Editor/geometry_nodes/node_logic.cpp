#include "geom_node_base.h"
#include "nodes/core/io/json.hpp"

// Logic / decision node family. These nodes give a per-prim node graph
// "behavior" semantics on top of the dataflow executor -- the UE-style
// "attach a brain to an object" pattern, expressed as nodes:
//
//   * fsm_state_machine keeps its current state + state time in per-node
//     storage (Node::storage), which the executor persists across frames --
//     the same channel the simulation zone's feedback loop relies on. It is
//     ALWAYS_DIRTY so it ticks every frame even though its inputs (a constant
//     next-state and threshold) never change.
//   * input_move_axis exposes the gameplay input snapshot carried in
//     GeomPayload (filled by the stage from InputState), so a graph can
//     branch on player input.
//
// Decisions compose with the existing value/equal nodes: compare "State"
// against a value_string constant, gate actions with logic_switch_float,
// then feed the result into ordinary geometry nodes.

namespace {

struct FSMStorage {
    std::string current;
    float time = 0.0f;
    bool initialized = false;
    static constexpr bool has_storage = true;

    nlohmann::json serialize() const
    {
        nlohmann::json j;
        j["current"] = current;
        j["time"] = time;
        j["initialized"] = initialized;
        return j;
    }

    void deserialize(const nlohmann::json& j)
    {
        current = j.value("current", std::string("idle"));
        time = j.value("time", 0.0f);
        initialized = j.value("initialized", false);
    }
};

}  // namespace

NODE_DEF_OPEN_SCOPE

NODE_DECLARATION_FUNCTION(fsm_state_machine)
{
    b.add_input<std::string>("Next State").default_val("state_1");
    b.add_input<float>("Advance After (s)")
        .default_val(-1.0f);                       // -1: never auto-advance
    b.add_input<bool>("Jump").default_val(false);  // switch immediately
    b.add_output<std::string>("State");
    b.add_output<float>("State Time");
    b.add_output<bool>("Changed");
}

NODE_EXECUTION_FUNCTION(fsm_state_machine)
{
    const float delta_time =
        params.get_global_payload<GeomPayload&>().delta_time;
    std::string next_state(params.get_input<std::string>("Next State").c_str());
    auto advance_after = params.get_input<float>("Advance After (s)");
    auto jump = params.get_input<bool>("Jump");

    auto& s = params.get_storage<FSMStorage&>();
    bool changed = false;
    if (!s.initialized) {
        s.initialized = true;
        s.current = "idle";
        s.time = 0.0f;
        changed = true;
    }

    s.time += delta_time;
    if (jump || (advance_after >= 0.0f && s.time >= advance_after)) {
        if (next_state != s.current) {
            s.current = next_state;
            changed = true;
        }
        s.time = 0.0f;
    }

    params.set_output("State", s.current);
    params.set_output("State Time", s.time);
    params.set_output("Changed", changed);
    return true;
}

NODE_DECLARATION_ALWAYS_DIRTY(fsm_state_machine);

NODE_DECLARATION_FUNCTION(logic_switch_float)
{
    b.add_input<bool>("Condition").default_val(false);
    b.add_input<float>("If True").default_val(1.0f);
    b.add_input<float>("If False").default_val(0.0f);
    b.add_output<float>("Value");
}

NODE_EXECUTION_FUNCTION(logic_switch_float)
{
    auto condition = params.get_input<bool>("Condition");
    auto if_true = params.get_input<float>("If True");
    auto if_false = params.get_input<float>("If False");

    params.set_output("Value", condition ? if_true : if_false);
    return true;
}

NODE_DECLARATION_FUNCTION(input_move_axis)
{
    b.add_output<float>("Move X");  // strafe, D positive
    b.add_output<float>("Move Y");  // forward, W positive
    b.add_output<bool>("Run Held");
}

NODE_EXECUTION_FUNCTION(input_move_axis)
{
    const auto& payload = params.get_global_payload<GeomPayload&>();
    params.set_output("Move X", payload.move_axis.x);
    params.set_output("Move Y", payload.move_axis.y);
    params.set_output("Run Held", payload.run_held);
    return true;
}

NODE_DEF_CLOSE_SCOPE
