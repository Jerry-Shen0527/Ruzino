#!/usr/bin/env python3
"""Generate the multi-character brain demo scene (Z-up, meters).

Four BOTs share one checkerboard stage, each with a DIFFERENT brain — three
carry FSM node graphs (attached at generation time as `node_json`), one is
player-driven for contrast:

  /Player      (blue)    NO brain — WASD player control (follow camera)
  /Latecomer   (orange)  idle 3.0 s -> walks +Y at 1.0 m/s
  /Eastward    (green)   idle 1.0 s -> walks +X at 1.4 m/s
  /Sprinter    (red)     idle 1.5 s -> RUNS +Y at 0.9 x1.9 m/s

Each brain is the same 6-node graph shape (fsm_state_machine -> equal ->
logic_switch_{float,bool} x3 -> output_move_intent) with different sockets;
at runtime Stage::tick cooks each graph on its prim, the graph authors
`character:intent*` overs, and CharacterControllerSystem turns them into
kinematic walking — brain-driven characters, zero per-character C++.

Run (any python with the Ruzino environment, or from repo root):

    python scripts/gen_character_brain_demo.py
    python scripts/gen_character_brain_demo.py -o path/to/scene.usda

Then: Binaries/Release/Ruzino.exe <scene path>
"""
import argparse
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BIN = ROOT / "Binaries" / "Release"

sys.path.insert(0, str(BIN))
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "source" / "Core" / "rznode" / "python"))
os.environ.setdefault("PXR_USD_WINDOWS_DLL_PATH", str(BIN))
# ruzino_graph's node plugins (node_*.dll) resolve via the process PATH.
os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")

from pxr import Gf, Sdf, Usd, UsdGeom

import gen_character_walk_scene as walk
from ruzino_graph import RuzinoGraph

# One row per character: identity, body tint, start pose, body tunables and
# the brain spec (None = player-driven). Single source of truth — the
# regression test imports this table to derive its expected displacements.
CHARACTERS = [
    {
        "name": "Player",
        "color": (0.15, 0.38, 0.75),
        "pos": (0.0, -6.0),
        "heading_deg": 180.0,   # faces -Y, into the lit half (like the walk demo)
        "move_speed": 3.0,
        "brain": None,
    },
    {
        "name": "Latecomer",
        "color": (0.80, 0.36, 0.12),
        "pos": (-6.0, 0.0),
        "heading_deg": 0.0,     # faces +Y, its travel direction
        "move_speed": 1.0,
        "brain": {"state": "walk", "after_s": 3.0, "move_x": 0.0, "move_y": 1.0,
                  "run": False},
    },
    {
        "name": "Eastward",
        "color": (0.16, 0.60, 0.24),
        "pos": (-9.0, 9.0),
        "heading_deg": -90.0,   # faces +X
        "move_speed": 1.4,
        "brain": {"state": "go", "after_s": 1.0, "move_x": 1.0, "move_y": 0.0,
                  "run": False},
    },
    {
        "name": "Sprinter",
        "color": (0.75, 0.16, 0.16),
        "pos": (6.0, 0.0),
        "heading_deg": 0.0,
        "move_speed": 0.9,
        "brain": {"state": "run", "after_s": 1.5, "move_x": 0.0, "move_y": 1.0,
                  "run": True},
    },
]


# --------------------------------------------------------------------------
# parameterized character (mesh helpers reused from the walk scene generator)
# --------------------------------------------------------------------------
def build_character_at(stage, spec):
    root_path = f"/{spec['name']}"
    root = UsdGeom.Xform.Define(stage, root_path)
    prim = root.GetPrim()
    prim.CreateAttribute("character:controller", Sdf.ValueTypeNames.Bool,
                         True).Set(True)
    prim.CreateAttribute("character:moveSpeed", Sdf.ValueTypeNames.Float,
                         True).Set(spec["move_speed"])
    prim.CreateAttribute("character:runMultiplier", Sdf.ValueTypeNames.Float,
                         True).Set(1.9)
    prim.CreateAttribute("character:strideLength", Sdf.ValueTypeNames.Float,
                         True).Set(1.35)
    x, y = spec["pos"]
    UsdGeom.Xformable(prim).MakeMatrixXform().Set(
        walk._matrix_xform((x, y, 0.0), (0.0, 0.0, spec["heading_deg"])))

    body = walk.make_material(
        stage, f"/Looks/{spec['name']}Body", spec["color"])
    limb = walk.make_material(stage, "/Looks/LimbMat", (0.22, 0.25, 0.32))
    skin = walk.make_material(stage, "/Looks/SkinMat", (0.87, 0.68, 0.55))

    p = root_path
    walk.define_joint(stage, f"{p}/Hips", (0, 0, 0.98))
    walk.define_mesh(stage, f"{p}/Hips/PelvisMesh",
                     *walk.box_mesh((0, 0, -0.03), (0.30, 0.19, 0.14)), body)

    walk.define_joint(stage, f"{p}/Hips/Spine", (0, 0.02, 0.10))
    walk.define_joint(stage, f"{p}/Hips/Spine/Chest", (0, 0.01, 0.15))
    walk.define_mesh(stage, f"{p}/Hips/Spine/Chest/TorsoMesh",
                     *walk.box_mesh((0, 0.01, 0.13), (0.34, 0.20, 0.30)), body)

    walk.define_joint(stage, f"{p}/Hips/Spine/Chest/Neck", (0, 0, 0.28))
    walk.define_joint(stage, f"{p}/Hips/Spine/Chest/Neck/Head", (0, 0, 0.08))
    walk.define_mesh(stage, f"{p}/Hips/Spine/Chest/Neck/Head/HeadMesh",
                     *walk.sphere_mesh((0, 0.01, 0.08), 0.105), skin)

    for side, sx in (("L", 1), ("R", -1)):
        shoulder = f"{p}/Hips/Spine/Chest/{side}_UpperArm"
        walk.define_joint(stage, shoulder, (sx * 0.215, 0, 0.21))
        walk.define_mesh(stage, shoulder + "/UpperArmMesh",
                         *walk.capsule_mesh((0, 0, 0), (0, 0, -0.26), 0.042),
                         limb)
        elbow = f"{shoulder}/{side}_Forearm"
        walk.define_joint(stage, elbow, (0, 0, -0.27))
        walk.define_mesh(stage, elbow + "/ForearmMesh",
                         *walk.capsule_mesh((0, 0, 0), (0, 0, -0.24), 0.037),
                         skin)
        hand = f"{elbow}/{side}_Hand"
        walk.define_joint(stage, hand, (0, 0, -0.25))
        walk.define_mesh(stage, hand + "/HandMesh",
                         *walk.box_mesh((0, 0, -0.07), (0.075, 0.05, 0.15)),
                         skin)

    for side, sx in (("L", 1), ("R", -1)):
        thigh = f"{p}/Hips/{side}_Thigh"
        walk.define_joint(stage, thigh, (sx * 0.10, 0, -0.05))
        walk.define_mesh(stage, thigh + "/ThighMesh",
                         *walk.capsule_mesh((0, 0, 0), (0, 0, -0.42), 0.068),
                         limb)
        shin = f"{thigh}/{side}_Shin"
        walk.define_joint(stage, shin, (0, 0, -0.44))
        walk.define_mesh(stage, shin + "/ShinMesh",
                         *walk.capsule_mesh((0, 0, 0), (0, 0, -0.40), 0.054),
                         limb)
        foot = f"{shin}/{side}_Foot"
        walk.define_joint(stage, foot, (0, 0, -0.42))
        walk.define_mesh(stage, foot + "/FootMesh",
                         *walk.box_mesh((0, 0.05, -0.035), (0.09, 0.26, 0.07)),
                         limb)
    return prim


# --------------------------------------------------------------------------
# brain graph (same shape for every brain-driven character, sockets differ)
# --------------------------------------------------------------------------
def build_brain_graph(name, brain):
    """fsm -> equal -> 3x logic_switch -> output_move_intent.

    The intent authored per frame is (0, 0, false) while the FSM sits in
    "idle" and (move_x, move_y, run) once it has advanced to `brain.state`.
    """
    g = RuzinoGraph(f"{name}Brain")
    g.loadConfiguration(str(BIN / "geometry_nodes.json"))
    g.loadConfiguration(str(BIN / "basic_nodes.json"))

    fsm = g.createNode("fsm_state_machine", name="Brain")
    tag = g.createNode("string", name="StateTag")
    is_go = g.createNode("equal", name="IsGo")
    gate_x = g.createNode("logic_switch_float", name="GateX")
    gate_y = g.createNode("logic_switch_float", name="GateY")
    gate_run = g.createNode("logic_switch_bool", name="GateRun")
    intent = g.createNode("output_move_intent", name="Intent")

    g.addEdge(fsm, "State", is_go, "A")
    g.addEdge(tag, "out_value", is_go, "B")
    g.addEdge(is_go, "Equal", gate_x, "Condition")
    g.addEdge(is_go, "Equal", gate_y, "Condition")
    g.addEdge(is_go, "Equal", gate_run, "Condition")
    g.addEdge(gate_x, "Value", intent, "Move X")
    g.addEdge(gate_y, "Value", intent, "Move Y")
    g.addEdge(gate_run, "Value", intent, "Run")

    g.setSocketDefault(fsm, "Next State", brain["state"])
    g.setSocketDefault(fsm, "Advance After (s)", brain["after_s"])
    g.setSocketDefault(tag, "in_value", brain["state"])
    g.setSocketDefault(gate_x, "If True", brain["move_x"])
    g.setSocketDefault(gate_y, "If True", brain["move_y"])
    g.setSocketDefault(gate_run, "If True", brain["run"])
    return g


def attach_brain(stage, spec):
    """Serialize the brain graph onto the prim (node_json + Animatable).

    Mirrors ruzino_graph.apply_to_stage's persistence part (step 5 there —
    setting a live GeomPayload — only matters for in-process execution, not
    for authoring a scene file).
    """
    g = build_brain_graph(spec["name"], spec["brain"])
    prim = stage.GetPrimAtPath(Sdf.Path(f"/{spec['name']}"))
    prim.CreateAttribute("node_json", Sdf.ValueTypeNames.String).Set(
        g.serialize())
    prim.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)


# --------------------------------------------------------------------------
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "-o", "--output",
        default=str(BIN / "demo_scenes" / "character_brain_demo.usda"))
    args = parser.parse_args()

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.exists():
        out.unlink()

    stage = Usd.Stage.CreateNew(str(out))
    stage.SetMetadata("metersPerUnit", 1.0)
    stage.SetMetadata("upAxis", "Z")

    walk.build_ground(stage)
    walk.build_lights(stage)
    for spec in CHARACTERS:
        build_character_at(stage, spec)
        if spec["brain"]:
            attach_brain(stage, spec)
    walk.build_camera(stage)
    # Follow the player character (the one BOT without a brain).
    cam = stage.GetPrimAtPath("/FreeCamera")
    cam.CreateAttribute("third_person:followTarget",
                        Sdf.ValueTypeNames.String, True).Set("/Player")

    stage.GetRootLayer().Save()
    print(f"[character_brain_demo] wrote {out}")
    for spec in CHARACTERS:
        brain = spec["brain"]
        desc = (f"brain: idle {brain['after_s']}s -> "
                f"move=({brain['move_x']}, {brain['move_y']}) "
                f"run={brain['run']}" if brain else "no brain (player WASD)")
        print(f"  /{spec['name']:<10} {desc}")


if __name__ == "__main__":
    main()
