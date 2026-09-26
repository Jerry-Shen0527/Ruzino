"""
Headless decision-layer test: FSM + input nodes driving geometry through a
simulation zone, built purely from the Python node-graph API.

Graph under test (test_fsm_switches_after_timeout):

    create_box_grid --Geometry--> [ simulation_in ]
    [ simulation_in ] --Geometry--> transform_geom (Translate X = gate)
    transform_geom --Geometry--> [ simulation_out ]
    [ simulation_out ] --Geometry--> write_usd

    fsm_state_machine --State--> equal.A
    string("patrol")  ----------> equal.B
    equal.Equal ----------------> logic_switch_float.Condition
    float(0.1) -----------------> logic_switch_float.If True
    float(0.0) -----------------> logic_switch_float.If False
    logic_switch_float.Value ---> transform_geom."Translate X"

The fsm_state_machine node starts in "idle" and auto-advances to "patrol"
after 0.5 s. While idle the gate is 0.0 (box never moves); while patrolling
the gate is 0.1 / frame and the simulation-zone feedback loop accumulates it
(same mechanism as test_sim_gridbox). 90 ticks @ 60 fps = 0.5 s idle + 1.0 s
patrol, so the expected final X offset is 60 * 0.1 = 6.0 -- decisively NOT
~0 (fsm never advanced) and NOT ~9.0 (fsm never idled).

test_input_move_axis_drives_transform covers the GeomPayload input bridge:
`stage_py.Stage.set_move_input` feeds the axis override, `input_move_axis`
reads it back out of the payload, and 30 ticks of Move X = 0.1 accumulate
to ~3.0.

Environment is set up by source/tests/conftest.py.
"""

import os
from pathlib import Path

import numpy as np
import pytest

from conftest import TEST_OUTPUT_DIR

PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent
BINARY_DIR = PROJECT_ROOT / "Binaries" / "Release"
OUTPUT_DIR = Path(TEST_OUTPUT_DIR) / "fsm_nodes"

FPS = 60.0
DT = 1.0 / FPS


def _build_fsm_graph():
    """Grid -> zone -> transform, with the per-frame translate gated by an
    fsm_state_machine -> equal -> logic_switch_float chain."""
    from ruzino_graph import RuzinoGraph

    g = RuzinoGraph("FsmDemo")
    g.loadConfiguration(str(BINARY_DIR / "geometry_nodes.json"))
    g.loadConfiguration(str(BINARY_DIR / "basic_nodes.json"))

    grid = g.createNode("create_box_grid", name="Grid")
    sim_in, sim_out = g.createSimulationZone()
    transform = g.createNode("transform_geom", name="Transform")
    write = g.createNode("write_usd", name="Output")

    fsm = g.createNode("fsm_state_machine", name="Brain")
    constant = g.createNode("string", name="PatrolName")
    equal = g.createNode("equal", name="IsPatrol")
    on = g.createNode("float", name="PatrolSpeed")
    off = g.createNode("float", name="IdleSpeed")
    gate = g.createNode("logic_switch_float", name="SpeedGate")

    g.addEdge(grid, "Geometry", sim_in, "Simulation In")
    g.addEdge(sim_in, "Simulation Out", transform, "Geometry")
    g.addEdge(transform, "Geometry", sim_out, "Simulation In")
    g.addEdge(sim_out, "Simulation Out", write, "Geometry")

    g.addEdge(fsm, "State", equal, "A")
    g.addEdge(constant, "out_value", equal, "B")
    g.addEdge(equal, "Equal", gate, "Condition")
    g.addEdge(on, "out_value", gate, "If True")
    g.addEdge(off, "out_value", gate, "If False")
    g.addEdge(gate, "Value", transform, "Translate X")

    g.setSocketDefault(fsm, "Next State", "patrol")
    g.setSocketDefault(fsm, "Advance After (s)", 0.5)
    g.setSocketDefault(constant, "in_value", "patrol")
    g.setSocketDefault(on, "in_value", 0.1)
    g.setSocketDefault(off, "in_value", 0.0)
    g.setSocketDefaults({
        (grid, "resolution_x"): 2,
        (grid, "resolution_y"): 2,
        (grid, "resolution_z"): 2,
        (grid, "width"): 1.0,
        (grid, "height"): 1.0,
        (grid, "depth"): 1.0,
    })

    assert sim_in.paired_node is sim_out, "zone pairing not established"
    return g


def _drive_ticks(stage, prim_path, num_ticks):
    from pxr import Sdf

    prim = stage.get_pxr_stage().GetPrimAtPath(Sdf.Path(prim_path))
    prim.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)

    for i in range(num_ticks):
        stage.set_render_time((i + 1) * DT)
        stage.tick(DT)
        stage.finish_tick()
    stage.save()


def _read_x_mean(stage, prim_path):
    from pxr import Sdf

    prim = stage.get_pxr_stage().GetPrimAtPath(Sdf.Path(prim_path))
    points = prim.GetAttribute("points").Get()
    assert points is not None and len(points) > 0, "no points written to stage"
    verts = np.asarray([[p[0], p[1], p[2]] for p in points])
    return float(np.mean(verts[:, 0]))


def test_fsm_switches_after_timeout():
    """idle (0.5 s, no motion) then patrol (1.0 s, +0.1/frame) => x ~ 6.0."""
    try:
        import stage_py
    except ImportError:
        pytest.skip("stage_py not available")

    g = _build_fsm_graph()

    os.makedirs(OUTPUT_DIR, exist_ok=True)
    out_usd = str(OUTPUT_DIR / "fsm_switch.usdc")
    if os.path.exists(out_usd):
        os.remove(out_usd)

    stage = stage_py.Stage(out_usd)
    prim_path = "/FsmBox"
    from pxr import UsdGeom

    UsdGeom.Mesh.Define(stage.get_pxr_stage(), prim_path)
    g.apply_to_stage(stage, prim_path)

    _drive_ticks(stage, prim_path, num_ticks=90)
    x_mean = _read_x_mean(stage, prim_path)

    # 0.0 would mean the FSM never left idle; 9.0 would mean it never idled.
    print(f"  90 ticks, final x_mean={x_mean:.4f} (expected ~6.0)")
    assert 5.5 < x_mean < 6.6, (
        f"expected x_mean ~6.0 (0.5 s idle then patrol), got {x_mean:.4f}")


def test_input_move_axis_drives_transform():
    """set_move_input feeds GeomPayload; input_move_axis drives the gate."""
    try:
        import stage_py
    except ImportError:
        pytest.skip("stage_py not available")

    from ruzino_graph import RuzinoGraph

    g = RuzinoGraph("InputBridge")
    g.loadConfiguration(str(BINARY_DIR / "geometry_nodes.json"))

    grid = g.createNode("create_box_grid", name="Grid")
    sim_in, sim_out = g.createSimulationZone()
    transform = g.createNode("transform_geom", name="Transform")
    write = g.createNode("write_usd", name="Output")
    axis = g.createNode("input_move_axis", name="Input")

    g.addEdge(grid, "Geometry", sim_in, "Simulation In")
    g.addEdge(sim_in, "Simulation Out", transform, "Geometry")
    g.addEdge(transform, "Geometry", sim_out, "Simulation In")
    g.addEdge(sim_out, "Simulation Out", write, "Geometry")
    g.addEdge(axis, "Move X", transform, "Translate X")

    g.setSocketDefaults({
        (grid, "resolution_x"): 2,
        (grid, "resolution_y"): 2,
        (grid, "resolution_z"): 2,
        (grid, "width"): 1.0,
        (grid, "height"): 1.0,
        (grid, "depth"): 1.0,
    })

    os.makedirs(OUTPUT_DIR, exist_ok=True)
    out_usd = str(OUTPUT_DIR / "input_bridge.usdc")
    if os.path.exists(out_usd):
        os.remove(out_usd)

    stage = stage_py.Stage(out_usd)
    prim_path = "/InputBox"
    from pxr import UsdGeom

    UsdGeom.Mesh.Define(stage.get_pxr_stage(), prim_path)
    g.apply_to_stage(stage, prim_path)

    # Headless axis override: Move X = 0.1 every tick (30 ticks => ~3.0).
    stage.set_move_input(0.1, 0.0)
    _drive_ticks(stage, prim_path, num_ticks=30)
    x_mean = _read_x_mean(stage, prim_path)

    print(f"  30 ticks, final x_mean={x_mean:.4f} (expected ~3.0)")
    assert 2.4 < x_mean < 3.6, (
        f"expected x_mean ~3.0 from move axis, got {x_mean:.4f}")
